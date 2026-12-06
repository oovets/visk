package main

import (
	"bytes"
	"context"
	"encoding/json"
	"io"
	"os"
	"path/filepath"
	"testing"

	"github.com/oovets/imessage-tui/models"
	"github.com/oovets/imessage-tui/provider"
)

type fakeProvider struct {
	provider.Provider
	rows      []models.Message
	lastChat  string
	lastText  string
	lastReply string
	lastLimit int
	downloads int
	streamed  []string
	content   []byte
}

func (f *fakeProvider) Messages(chat string, limit int) ([]models.Message, error) {
	f.lastChat, f.lastLimit = chat, limit
	return f.rows, nil
}

func (f *fakeProvider) Send(chat, text, replyTo, _ string) error {
	f.lastChat, f.lastText, f.lastReply = chat, text, replyTo
	return nil
}

func (f *fakeProvider) DownloadAttachment(models.Attachment) ([]byte, string, error) {
	f.downloads++
	return []byte{1, 2, 3}, "image/jpeg", nil
}

func (f *fakeProvider) StreamAttachment(_ context.Context, att models.Attachment, w io.Writer, limit int64) (string, error) {
	f.streamed = append(f.streamed, att.GUID)
	for chunk := range bytes.SplitSeq(f.content, nil) {
		if limit -= int64(len(chunk)); limit < 0 {
			return "", provider.ErrAttachmentTooLarge
		}
		if _, err := w.Write(chunk); err != nil {
			return "", err
		}
	}
	return att.MimeType, nil
}

// photoProvider has a profile photo for one chat.
type photoProvider struct {
	fakeProvider
	chat    string
	picture []byte
}

func (p *photoProvider) Chats(int) ([]models.Chat, error) {
	return []models.Chat{{GUID: p.chat, ChatIdentifier: "u456"}, {GUID: "tg:123:u789", ChatIdentifier: "u789"}}, nil
}

func (p *photoProvider) ChatPhotoID(chat string) string {
	if chat == p.chat {
		return "77"
	}
	return ""
}

func (p *photoProvider) ChatPhoto(_ context.Context, chat string, w io.Writer, limit int64) (string, error) {
	if chat != p.chat {
		return "", provider.ErrNoChatPhoto
	}
	if int64(len(p.picture)) > limit {
		return "", provider.ErrAttachmentTooLarge
	}
	_, err := w.Write(p.picture)
	return "image/jpeg", err
}

func TestChatPhotosCarryTheirIDAndPicture(t *testing.T) {
	const chat = "tg:123:u456"
	fake := &photoProvider{chat: chat, picture: []byte("jpeg")}
	connection := backend{Provider: fake, AttachmentStore: fake}
	b := newBridge(backends{map[string]backend{"123": connection}, []backend{connection}}, nil)

	rows, problem := b.chats(10)
	if problem != "" || len(rows) != 2 || rows[0].PhotoID != "77" || rows[1].PhotoID != "" {
		t.Fatalf("chat rows: %#v %q", rows, problem)
	}
	encoded, _ := json.Marshal(rows[1])
	if bytes.Contains(encoded, []byte("photoId")) {
		t.Fatalf("a chat without a photo still names one: %s", encoded)
	}

	res := b.handle(request{ID: 1, Method: "chatPhoto", ChatGUID: chat})
	encoded, _ = json.Marshal(res.Data)
	var picture struct {
		Base64   []byte `json:"base64"`
		MimeType string `json:"mimeType"`
		PhotoID  string `json:"photoId"`
	}
	if res.Error != "" || json.Unmarshal(encoded, &picture) != nil || string(picture.Base64) != "jpeg" ||
		picture.MimeType != "image/jpeg" || picture.PhotoID != "77" {
		t.Fatalf("photo: %#v", res)
	}
	if res := b.handle(request{ID: 2, Method: "chatPhoto", ChatGUID: "tg:123:u789"}); res.Error != "not_found" {
		t.Fatalf("a chat without a photo: %#v", res)
	}
	if res := b.handle(request{ID: 3, Method: "chatPhoto", ChatGUID: "tg:999:u456"}); res.Error != "invalid_request" {
		t.Fatalf("another account's chat: %#v", res)
	}
	fake.picture = make([]byte, maxChatPhoto+1)
	if res := b.handle(request{ID: 4, Method: "chatPhoto", ChatGUID: chat}); res.Error != "too_large" {
		t.Fatalf("an oversized photo: %#v", res)
	}

	plain := &fakeProvider{}
	without := backend{Provider: plain, AttachmentStore: plain}
	b = newBridge(backends{map[string]backend{"123": without}, []backend{without}}, nil)
	if res := b.handle(request{ID: 5, Method: "chatPhoto", ChatGUID: chat}); res.Error != "unavailable" {
		t.Fatalf("a backend without photos: %#v", res)
	}
}

func TestSendReplyRequiresAMessageInTheSameChat(t *testing.T) {
	const chat = "tg:123:u456"
	for _, tt := range []struct {
		name, target, wantError string
	}{
		{name: "ordinary send"},
		{name: "reply", target: chat + ":7"},
		{name: "malformed message ID", target: chat + ":bad", wantError: "invalid_request"},
		{name: "different chat", target: "tg:123:u789:7", wantError: "invalid_request"},
		{name: "different account", target: "tg:456:u456:7", wantError: "invalid_request"},
	} {
		t.Run(tt.name, func(t *testing.T) {
			fake := &fakeProvider{}
			connection := backend{Provider: fake}
			b := newBridge(backends{map[string]backend{"123": connection}, []backend{connection}}, nil)
			res := b.handle(request{ID: 1, Method: "send", ChatGUID: chat, Text: "answer", ReplyToGUID: tt.target})
			if res.Error != tt.wantError {
				t.Fatalf("error = %q, want %q", res.Error, tt.wantError)
			}
			if tt.wantError != "" {
				if fake.lastText != "" {
					t.Fatal("an invalid reply reached the provider")
				}
			} else if fake.lastChat != chat || fake.lastText != "answer" || fake.lastReply != tt.target {
				t.Fatalf("send lost its inputs: %q, %q, %q", fake.lastChat, fake.lastText, fake.lastReply)
			}
		})
	}
}

func TestHistoryRoutesToTheRightChatAndKeepsReactions(t *testing.T) {
	const chat = "tg:123:u456"
	const image = "tgfile:123:u456:7"
	fake := &fakeProvider{rows: []models.Message{{
		GUID:           chat + ":7",
		ReplyToGUID:    chat + ":3",
		ReplyQuote:     "selected text",
		ReactionCounts: map[string]int{"👍": 2},
		Attachments:    []models.Attachment{{GUID: image, MimeType: "image/jpeg", FileName: "photo-7.jpg"}},
	}}}
	connection := backend{Provider: fake, AttachmentStore: fake}
	b := newBridge(backends{map[string]backend{"123": connection}, []backend{connection}}, nil)
	res := b.handle(request{ID: 1, Method: "messages", ChatGUID: chat, Limit: 200})
	rows, ok := res.Data.([]messageRow)
	if res.Error != "" || !ok || len(rows) != 1 || fake.lastChat != chat || fake.lastLimit != maxChatCount {
		t.Fatalf("unexpected response: %#v", res)
	}

	encoded, err := json.Marshal(rows[0])
	if err != nil {
		t.Fatal(err)
	}
	var result struct {
		ChatGUID       string         `json:"chatGuid"`
		ReplyTo        string         `json:"threadOriginatorGuid"`
		ReplyQuote     string         `json:"replyQuote"`
		ReactionCounts map[string]int `json:"reactionCounts"`
	}
	if err := json.Unmarshal(encoded, &result); err != nil {
		t.Fatal(err)
	}
	if result.ChatGUID != chat || result.ReplyTo != chat+":3" || result.ReplyQuote != "selected text" || result.ReactionCounts["👍"] != 2 {
		t.Fatalf("message lost metadata: %s", encoded)
	}
	if len(rows[0].Attachments) != 1 || !rows[0].Attachments[0].Preview {
		t.Fatalf("native photo was not marked for preview: %s", encoded)
	}

	target := b.handle(request{ID: 2, Method: "message", ChatGUID: chat, MessageGUID: chat + ":7"})
	original, ok := target.Data.(messageRow)
	if target.Error != "" || !ok || original.GUID != chat+":7" {
		t.Fatalf("original reply did not resolve: %#v", target)
	}
	wrongChat := b.handle(request{ID: 3, Method: "message", ChatGUID: chat, MessageGUID: "tg:123:u999:7"})
	if wrongChat.Error != "invalid_request" {
		t.Fatalf("cross-chat reply was accepted: %#v", wrongChat)
	}
	res = b.handle(request{ID: 4, Method: "attachment", ChatGUID: "tg:123:u999", AttachmentGUID: image})
	if res.Error != "invalid_request" || fake.downloads != 0 {
		t.Fatalf("cross-chat attachment was accepted: %#v", res)
	}
	res = b.handle(request{ID: 5, Method: "attachment", ChatGUID: chat, AttachmentGUID: image})
	if res.Error != "" || fake.downloads != 1 {
		t.Fatalf("attachment was not downloaded: %#v", res)
	}
	res = b.handle(request{ID: 6, Method: "send", ChatGUID: chat, Text: "answer"})
	if res.Error != "" || fake.lastChat != chat || fake.lastText != "answer" {
		t.Fatalf("send did not reach Telegram chat: %#v", res)
	}
	res = b.handle(request{ID: 7, Method: "send", ChatGUID: "iMessage;-;demo@example.invalid", Text: "answer"})
	if res.Error != "invalid_request" {
		t.Fatalf("send accepted a different network: %#v", res)
	}
}

func TestDocumentsAreSavedToANewFileUnderTheLimit(t *testing.T) {
	const chat = "tg:123:u456"
	const video = "tgfile:123:u456:8"
	fake := &fakeProvider{content: []byte("0123456789"), rows: []models.Message{{
		GUID: chat + ":8",
		Attachments: []models.Attachment{{
			GUID: video, MimeType: "video/mp4", FileName: "clip.mp4", TotalBytes: 10,
			Path: "/home/someone/clip.mp4", SourceURL: "https://example.invalid/clip",
		}},
	}}}
	connection := backend{Provider: fake, AttachmentStore: fake}
	var events []progressEvent
	b := newBridge(backends{map[string]backend{"123": connection}, []backend{connection}}, func(value any) error {
		if event, ok := value.(progressEvent); ok {
			events = append(events, event)
		}
		return nil
	})
	res := b.handle(request{ID: 1, Method: "messages", ChatGUID: chat, Limit: 200})
	rows, ok := res.Data.([]messageRow)
	if res.Error != "" || !ok || len(rows) != 1 || len(rows[0].Attachments) != 1 {
		t.Fatalf("document was not listed: %#v", res)
	}
	listed := rows[0].Attachments[0]
	if listed.Preview || listed.GUID != video || listed.MimeType != "video/mp4" || listed.FileName != "clip.mp4" ||
		listed.TotalBytes != 10 || listed.Path != "" || listed.SourceURL != "" {
		t.Fatalf("document row is wrong: %#v", listed)
	}
	// Documents never come back in memory.
	res = b.handle(request{ID: 2, Method: "attachment", ChatGUID: chat, AttachmentGUID: video})
	if res.Error != "invalid_request" || fake.downloads != 0 {
		t.Fatalf("document was downloaded into memory: %#v", res)
	}

	dir := t.TempDir()
	path := filepath.Join(dir, "clip")
	save := func(id int64, req request) response {
		req.ID, req.Method = id, "saveAttachment"
		return b.handleSave(context.Background(), req)
	}
	for _, bad := range []request{
		{ChatGUID: chat, AttachmentGUID: video, Path: "clip", Limit: 100},
		{ChatGUID: chat, AttachmentGUID: video, Path: dir + "/../clip", Limit: 100},
		{ChatGUID: chat, AttachmentGUID: video, Path: path, Limit: 0},
		{ChatGUID: "tg:123:u999", AttachmentGUID: video, Path: path, Limit: 100},
		{ChatGUID: chat, AttachmentGUID: "tgfile:123:u456:99", Path: path, Limit: 100},
	} {
		if res := save(3, bad); res.Error != "invalid_request" {
			t.Fatalf("accepted %+v: %#v", bad, res)
		}
	}
	if len(fake.streamed) != 0 {
		t.Fatal("an invalid save reached Telegram")
	}

	if res := save(4, request{ChatGUID: chat, AttachmentGUID: video, Path: path, Limit: 4}); res.Error != "too_large" {
		t.Fatalf("over the limit: %#v", res)
	}
	if _, err := os.Stat(path); !os.IsNotExist(err) {
		t.Fatal("a partial file was left behind")
	}

	res = save(5, request{ChatGUID: chat, AttachmentGUID: video, Path: path, Limit: 100})
	if res.Error != "" {
		t.Fatalf("save failed: %#v", res)
	}
	data, err := os.ReadFile(path)
	info, statErr := os.Stat(path)
	if err != nil || statErr != nil || string(data) != "0123456789" || info.Mode().Perm() != 0o600 {
		t.Fatalf("saved %q, mode %v: %v %v", data, info.Mode(), err, statErr)
	}
	if len(events) == 0 || events[0].Data.Path != path || events[0].Data.Total != 10 {
		t.Fatalf("progress = %#v", events)
	}

	// An existing file is never written over.
	if err := os.WriteFile(path, []byte("keep"), 0o600); err != nil {
		t.Fatal(err)
	}
	if res := save(6, request{ChatGUID: chat, AttachmentGUID: video, Path: path, Limit: 100}); res.Error != "request_failed" {
		t.Fatalf("wrote over a file: %#v", res)
	}
	if data, _ := os.ReadFile(path); string(data) != "keep" {
		t.Fatalf("file became %q", data)
	}
}

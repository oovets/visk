package main

import (
	"encoding/json"
	"testing"

	"github.com/oovets/imessage-tui/models"
	"github.com/oovets/imessage-tui/provider"
)

type fakeProvider struct {
	provider.Provider
	rows      []models.Message
	lastChat  string
	lastText  string
	lastLimit int
	downloads int
}

func (f *fakeProvider) Messages(chat string, limit int) ([]models.Message, error) {
	f.lastChat, f.lastLimit = chat, limit
	return f.rows, nil
}

func (f *fakeProvider) Send(chat, text, _, _ string) error {
	f.lastChat, f.lastText = chat, text
	return nil
}

func (f *fakeProvider) DownloadAttachment(models.Attachment) ([]byte, string, error) {
	f.downloads++
	return []byte{1, 2, 3}, "image/jpeg", nil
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
	b := bridge{backends: backends{map[string]backend{"123": connection}, []backend{connection}}, photos: make(map[string]photo)}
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

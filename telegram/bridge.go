package main

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"io"
	"sort"
	"strconv"
	"strings"
	"sync"

	"github.com/oovets/imessage-tui/models"
	"github.com/oovets/imessage-tui/provider"
	"github.com/oovets/imessage-tui/provider/telegram"
)

const (
	maxRequestSize = 64 * 1024
	maxAttachment  = 48 * 1024 * 1024
	maxChatCount   = 100
	maxPhotos      = 4096
)

type request struct {
	ID             int64  `json:"id"`
	Method         string `json:"method"`
	ChatGUID       string `json:"chatGuid"`
	MessageGUID    string `json:"messageGuid"`
	AttachmentGUID string `json:"attachmentGuid"`
	Limit          int    `json:"limit"`
	Text           string `json:"text"`
	ReplyToGUID    string `json:"replyToGuid"`
	EchoGUID       string `json:"echoGuid"`
}

type response struct {
	ID    int64  `json:"id"`
	Data  any    `json:"data"`
	Error string `json:"error,omitempty"`
}

type readyEvent struct {
	Event     string `json:"event"`
	Available bool   `json:"available"`
	Error     string `json:"error,omitempty"`
}

type updateEvent struct {
	Event string      `json:"event"`
	Data  *messageRow `json:"data,omitempty"`
}

type chatRow struct {
	GUID           string      `json:"guid"`
	DisplayName    string      `json:"displayName"`
	ChatIdentifier string      `json:"chatIdentifier"`
	Style          int         `json:"style,omitempty"`
	UnreadCount    int         `json:"unreadCount"`
	LastMessage    *previewRow `json:"lastMessage,omitempty"`
}

type previewRow struct {
	Text        string `json:"text"`
	DateCreated int64  `json:"dateCreated"`
}

type messageRow struct {
	models.Message
	ChatGUID       string              `json:"chatGuid"`
	Attachments    []models.Attachment `json:"attachments"`
	HasAttachments bool                `json:"hasAttachments"`
	ReactionCounts map[string]int      `json:"reactionCounts"`
}

type photo struct {
	chatGUID   string
	attachment models.Attachment
}

type bridge struct {
	backends
	photoMu sync.Mutex
	photos  map[string]photo
	order   []string
}

func serve(ctx context.Context, in io.Reader, out io.Writer, backends backends, status string) error {
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	b := bridge{backends: backends, photos: make(map[string]photo)}
	var outputMu sync.Mutex
	encoder := json.NewEncoder(out)
	write := func(value any) error {
		outputMu.Lock()
		defer outputMu.Unlock()
		return encoder.Encode(value)
	}
	if err := write(readyEvent{"ready", len(backends.ordered) > 0, status}); err != nil {
		return errors.New("could not write Telegram status")
	}

	for _, connection := range backends.ordered {
		go b.forward(ctx, connection.stream, write)
	}

	// Photo transfers may take longer than history and sending. Keep them
	// independent without opening an unbounded number of Telegram requests.
	requests := make(chan request, 64)
	for range 4 {
		go func() {
			for {
				select {
				case <-ctx.Done():
					return
				case req := <-requests:
					if err := write(b.handle(req)); err != nil {
						cancel()
						return
					}
				}
			}
		}()
	}

	scanner := bufio.NewScanner(in)
	scanner.Buffer(make([]byte, 4096), maxRequestSize)
	for scanner.Scan() && ctx.Err() == nil {
		var req request
		if json.Unmarshal(scanner.Bytes(), &req) != nil || req.ID <= 0 {
			if req.ID > 0 {
				if err := write(response{ID: req.ID, Error: "invalid_request"}); err != nil {
					return errors.New("could not write Telegram response")
				}
			}
			continue
		}
		select {
		case requests <- req:
		default:
			if err := write(response{ID: req.ID, Error: "busy"}); err != nil {
				return errors.New("could not write Telegram response")
			}
		}
	}
	if scanner.Err() != nil {
		return errors.New("could not read Telegram request")
	}
	return nil
}

func (b *bridge) forward(ctx context.Context, stream provider.Stream, write func(any) error) {
	for {
		select {
		case <-ctx.Done():
			return
		case update, open := <-stream.Events():
			if !open {
				return
			}
			var kind string
			switch update.Kind {
			case provider.EventNewMessage:
				kind = "new-message"
			case provider.EventUpdatedMessage:
				kind = "updated-message"
			default:
				continue
			}
			row := b.message(update.ChatGUID, update.Message)
			if write(updateEvent{kind, &row}) != nil {
				return
			}
		case <-stream.Reconnected():
			if write(updateEvent{Event: "resync"}) != nil {
				return
			}
		case <-stream.Overflowed():
			if write(updateEvent{Event: "resync"}) != nil {
				return
			}
		case <-stream.Disconnected():
			// gotd owns reconnection. Request a refresh only once it is ready.
		}
	}
}

func (b *bridge) handle(req request) response {
	res := response{ID: req.ID}
	if len(b.ordered) == 0 {
		res.Error = "unavailable"
		return res
	}
	if req.Method == "chats" {
		res.Data, res.Error = b.chats(limit(req.Limit, 50))
		return res
	}
	if req.Method == "attachment" {
		res.Data, res.Error = b.attachment(req)
		return res
	}
	connection, found := b.forChat(req.ChatGUID)
	if !found {
		res.Error = "invalid_request"
		return res
	}

	var err error
	switch req.Method {
	case "messages":
		var messages []models.Message
		messages, err = connection.Messages(req.ChatGUID, limit(req.Limit, 64))
		if err == nil {
			rows := make([]messageRow, 0, len(messages))
			for _, msg := range messages {
				rows = append(rows, b.message(req.ChatGUID, msg))
			}
			res.Data = rows
		}
	case "message":
		account, peer, _, ok := telegram.ParseMessageGUID(req.MessageGUID)
		if !ok || telegram.ChatGUID(account, peer) != req.ChatGUID {
			res.Error = "invalid_request"
			return res
		}
		var messages []models.Message
		messages, err = connection.Messages(req.ChatGUID, maxChatCount)
		for _, msg := range messages {
			if msg.GUID == req.MessageGUID {
				res.Data = b.message(req.ChatGUID, msg)
				break
			}
		}
	case "send":
		if strings.TrimSpace(req.Text) == "" {
			res.Error = "invalid_request"
			return res
		}
		if req.ReplyToGUID != "" {
			account, peer, _, ok := telegram.ParseMessageGUID(req.ReplyToGUID)
			if !ok || telegram.ChatGUID(account, peer) != req.ChatGUID {
				res.Error = "invalid_request"
				return res
			}
		}
		err = connection.Send(req.ChatGUID, req.Text, req.ReplyToGUID, req.EchoGUID)
	case "markRead":
		err = connection.MarkRead(req.ChatGUID)
	default:
		res.Error = "invalid_request"
		return res
	}
	if err != nil {
		res.Error = "request_failed"
	}
	return res
}

func limit(value, fallback int) int {
	if value <= 0 {
		return fallback
	}
	return min(value, maxChatCount)
}

func (b *bridge) forChat(id string) (backend, bool) {
	account, peer, ok := telegram.ParseChatGUID(id)
	if !ok || telegram.ChatGUID(account, peer) != id {
		return backend{}, false
	}
	connection, found := b.byAccount[account]
	return connection, found
}

func (b *bridge) chats(maximum int) ([]chatRow, string) {
	type result struct {
		items []models.Chat
		err   error
	}
	results := make([]result, len(b.ordered))
	var ready sync.WaitGroup
	for index, connection := range b.ordered {
		ready.Go(func() {
			items, err := connection.Chats(maximum)
			results[index] = result{items, err}
		})
	}
	ready.Wait()

	chats := make([]chatRow, 0, maximum)
	success := false
	for _, response := range results {
		if response.err != nil {
			continue
		}
		success = true
		for _, item := range response.items {
			row := chatRow{
				GUID: item.GUID, DisplayName: item.DisplayName, ChatIdentifier: item.ChatIdentifier,
				UnreadCount: item.UnreadCount,
			}
			if strings.HasPrefix(item.ChatIdentifier, "g") || strings.HasPrefix(item.ChatIdentifier, "c") {
				row.Style = 43
			}
			if item.LastMessageTime > 0 {
				row.LastMessage = &previewRow{item.LastMessageText, item.LastMessageTime}
			}
			chats = append(chats, row)
		}
	}
	if !success {
		return nil, "request_failed"
	}
	sort.SliceStable(chats, func(i, j int) bool {
		return previewTime(chats[i]) > previewTime(chats[j])
	})
	return chats[:min(maximum, len(chats))], ""
}

func previewTime(chat chatRow) int64 {
	if chat.LastMessage != nil {
		return chat.LastMessage.DateCreated
	}
	return 0
}

func (b *bridge) message(chatGUID string, msg models.Message) messageRow {
	row := messageRow{Message: msg, ChatGUID: chatGUID, ReactionCounts: msg.ReactionCounts, HasAttachments: len(msg.Attachments) > 0}
	for _, att := range msg.Attachments {
		if nativePhoto(msg.GUID, att) {
			row.Attachments = append(row.Attachments, att)
			b.rememberPhoto(chatGUID, att)
		}
	}
	if len(row.Attachments) == 0 {
		if account, peer, id, ok := telegram.ParseMessageGUID(msg.GUID); ok {
			b.invalidatePhoto(telegram.FileGUID(account, peer, id))
		}
	}
	return row
}

// Native Telegram photos are bounded by Telegram's image pipeline. Leave
// arbitrary documents (including image documents) as an attachment label,
// since the provider's download API buffers the file before returning it.
func nativePhoto(guid string, attachment models.Attachment) bool {
	account, peer, id, ok := telegram.ParseMessageGUID(guid)
	return ok && attachment.GUID == telegram.FileGUID(account, peer, id) &&
		attachment.MimeType == "image/jpeg" && attachment.FileName == "photo-"+strconv.Itoa(id)+".jpg"
}

func (b *bridge) rememberPhoto(chatGUID string, att models.Attachment) {
	b.photoMu.Lock()
	defer b.photoMu.Unlock()
	if _, exists := b.photos[att.GUID]; !exists {
		if len(b.order) == maxPhotos {
			delete(b.photos, b.order[0])
			b.order = b.order[1:]
		}
		b.order = append(b.order, att.GUID)
	}
	b.photos[att.GUID] = photo{chatGUID, att}
}

func (b *bridge) invalidatePhoto(guid string) {
	b.photoMu.Lock()
	defer b.photoMu.Unlock()
	if _, exists := b.photos[guid]; exists {
		b.photos[guid] = photo{}
	}
}

func (b *bridge) attachment(req request) (any, string) {
	b.photoMu.Lock()
	item, found := b.photos[req.AttachmentGUID]
	b.photoMu.Unlock()
	if !found || item.attachment.GUID == "" || (req.ChatGUID != "" && item.chatGUID != req.ChatGUID) {
		return nil, "invalid_request"
	}
	connection, found := b.forChat(item.chatGUID)
	if !found {
		return nil, "invalid_request"
	}
	bytes, mime, err := connection.DownloadAttachment(item.attachment)
	maxBytes := limitAttachment(req.Limit)
	if err != nil || mime != "image/jpeg" || len(bytes) == 0 || len(bytes) > maxBytes {
		return nil, "request_failed"
	}
	return struct {
		Base64 []byte `json:"base64"`
	}{bytes}, ""
}

func limitAttachment(value int) int {
	if value <= 0 {
		return maxAttachment
	}
	return min(value, maxAttachment)
}

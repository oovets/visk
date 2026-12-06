package main

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"io"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/oovets/imessage-tui/models"
	"github.com/oovets/imessage-tui/provider"
	"github.com/oovets/imessage-tui/provider/telegram"
)

const (
	maxRequestSize = 64 * 1024
	maxAttachment  = 48 * 1024 * 1024
	maxChatCount   = 100
	maxPhotos      = 4096
	maxSave        = 1024 * 1024 * 1024
	maxSaves       = 2
	saveTimeout    = 30 * time.Minute
	maxChatPhoto   = 256 * 1024
	photoTimeout   = 30 * time.Second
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
	Path           string `json:"path"`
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

type progressEvent struct {
	Event string       `json:"event"`
	Data  progressData `json:"data"`
}

type progressData struct {
	Path     string `json:"path"`
	Received int64  `json:"received"`
	Total    int64  `json:"total"`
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
	// PhotoID names the chat's profile or group photo and changes with it;
	// Visk asks for the picture with chatPhoto.
	PhotoID string `json:"photoId,omitempty"`
}

type previewRow struct {
	Text        string `json:"text"`
	DateCreated int64  `json:"dateCreated"`
}

type messageRow struct {
	models.Message
	ChatGUID       string          `json:"chatGuid"`
	Attachments    []attachmentRow `json:"attachments"`
	HasAttachments bool            `json:"hasAttachments"`
	ReactionCounts map[string]int  `json:"reactionCounts"`
}

// attachmentRow names a message's photo or file for Visk. Preview marks a
// native photo, the only kind the attachment method hands back in memory;
// anything else is saved to a file with saveAttachment.
type attachmentRow struct {
	models.Attachment
	Preview bool `json:"preview,omitempty"`
}

type photo struct {
	chatGUID   string
	attachment models.Attachment
	preview    bool
}

type bridge struct {
	backends
	photoMu sync.Mutex
	photos  map[string]photo
	order   []string
	write   func(any) error
	saveMu  sync.Mutex
	saves   map[string]context.CancelFunc
	slots   chan struct{}
}

func serve(ctx context.Context, in io.Reader, out io.Writer, backends backends, status string) error {
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	var outputMu sync.Mutex
	encoder := json.NewEncoder(out)
	write := func(value any) error {
		outputMu.Lock()
		defer outputMu.Unlock()
		return encoder.Encode(value)
	}
	b := newBridge(backends, write)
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
		if req.Method == "saveAttachment" {
			// A video can take minutes. It runs beside the workers, so photos
			// and sends never wait behind it.
			go func() {
				if err := write(b.handleSave(ctx, req)); err != nil {
					cancel()
				}
			}()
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

func newBridge(backends backends, write func(any) error) *bridge {
	return &bridge{backends: backends, photos: make(map[string]photo), write: write,
		saves: make(map[string]context.CancelFunc), slots: make(chan struct{}, maxSaves)}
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
	if req.Method == "cancelSave" {
		b.saveMu.Lock()
		if stop, found := b.saves[req.Path]; found {
			stop()
		}
		b.saveMu.Unlock()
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
	case "chatPhoto":
		res.Data, res.Error = chatPhoto(connection, req.ChatGUID)
		return res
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
	for index, response := range results {
		if response.err != nil {
			continue
		}
		success = true
		photoer, _ := b.ordered[index].Provider.(provider.ChatPhotoer)
		for _, item := range response.items {
			row := chatRow{
				GUID: item.GUID, DisplayName: item.DisplayName, ChatIdentifier: item.ChatIdentifier,
				UnreadCount: item.UnreadCount,
			}
			if photoer != nil {
				row.PhotoID = photoer.ChatPhotoID(item.GUID)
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
		if att.GUID == "" {
			continue
		}
		preview := nativePhoto(msg.GUID, att)
		b.rememberPhoto(chatGUID, att, preview)
		// Paths and URLs stay in the helper: Visk only needs to know what it is.
		row.Attachments = append(row.Attachments, attachmentRow{
			Attachment: models.Attachment{GUID: att.GUID, MimeType: att.MimeType, FileName: att.FileName, TotalBytes: att.TotalBytes},
			Preview:    preview,
		})
	}
	if len(row.Attachments) == 0 {
		if account, peer, id, ok := telegram.ParseMessageGUID(msg.GUID); ok {
			b.invalidatePhoto(telegram.FileGUID(account, peer, id))
		}
	}
	return row
}

// Native Telegram photos are bounded by Telegram's image pipeline, so only
// they come back in memory. Documents, image documents included, can be any
// size and are only ever streamed to a file, under a limit.
func nativePhoto(guid string, attachment models.Attachment) bool {
	account, peer, id, ok := telegram.ParseMessageGUID(guid)
	return ok && attachment.GUID == telegram.FileGUID(account, peer, id) &&
		attachment.MimeType == "image/jpeg" && attachment.FileName == "photo-"+strconv.Itoa(id)+".jpg"
}

func (b *bridge) rememberPhoto(chatGUID string, att models.Attachment, preview bool) {
	b.photoMu.Lock()
	defer b.photoMu.Unlock()
	if _, exists := b.photos[att.GUID]; !exists {
		if len(b.order) == maxPhotos {
			delete(b.photos, b.order[0])
			b.order = b.order[1:]
		}
		b.order = append(b.order, att.GUID)
	}
	b.photos[att.GUID] = photo{chatGUID, att, preview}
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
	if !found || !item.preview || item.attachment.GUID == "" || (req.ChatGUID != "" && item.chatGUID != req.ChatGUID) {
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

// chatPhoto answers with the small version of a chat's photo, in memory: it
// is a few kilobytes, and never more than maxChatPhoto.
func chatPhoto(connection backend, chatGUID string) (any, string) {
	photoer, ok := connection.Provider.(provider.ChatPhotoer)
	if !ok {
		return nil, "unavailable"
	}
	ctx, stop := context.WithTimeout(context.Background(), photoTimeout)
	defer stop()
	var picture bytes.Buffer
	mime, err := photoer.ChatPhoto(ctx, chatGUID, &picture, maxChatPhoto)
	switch {
	case errors.Is(err, provider.ErrNoChatPhoto):
		return nil, "not_found"
	case errors.Is(err, provider.ErrAttachmentTooLarge):
		return nil, "too_large"
	case err != nil || picture.Len() == 0:
		return nil, "request_failed"
	}
	return struct {
		Base64   []byte `json:"base64"`
		MimeType string `json:"mimeType"`
		PhotoID  string `json:"photoId"`
	}{picture.Bytes(), mime, photoer.ChatPhotoID(chatGUID)}, ""
}

func limitAttachment(value int) int {
	if value <= 0 {
		return maxAttachment
	}
	return min(value, maxAttachment)
}

func (b *bridge) handleSave(ctx context.Context, req request) response {
	res := response{ID: req.ID}
	if len(b.ordered) == 0 {
		res.Error = "unavailable"
		return res
	}
	res.Data, res.Error = b.saveAttachment(ctx, req)
	return res
}

// saveAttachment streams a listed photo or file into a new file at the path
// Visk chose in its private cache folder, stopping at the limit it gave.
func (b *bridge) saveAttachment(ctx context.Context, req request) (any, string) {
	if !filepath.IsAbs(req.Path) || filepath.Clean(req.Path) != req.Path || req.Limit <= 0 || req.Limit > maxSave {
		return nil, "invalid_request"
	}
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
	streamer, ok := connection.AttachmentStore.(provider.AttachmentStreamer)
	if !ok {
		return nil, "unavailable"
	}

	ctx, stop := context.WithTimeout(ctx, saveTimeout)
	defer stop()
	b.saveMu.Lock()
	if _, busy := b.saves[req.Path]; busy {
		b.saveMu.Unlock()
		return nil, "invalid_request"
	}
	b.saves[req.Path] = stop
	b.saveMu.Unlock()
	defer func() {
		b.saveMu.Lock()
		delete(b.saves, req.Path)
		b.saveMu.Unlock()
	}()

	select {
	case b.slots <- struct{}{}:
		defer func() { <-b.slots }()
	case <-ctx.Done():
		return nil, "request_failed"
	}

	// Never write over anything: the file must be new, and only Visk's user
	// may read it.
	file, err := os.OpenFile(req.Path, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
	if err != nil {
		return nil, "request_failed"
	}
	progress := &progressWriter{w: file, path: req.Path, total: item.attachment.TotalBytes, write: b.write}
	mime, err := streamer.StreamAttachment(ctx, item.attachment, progress, int64(req.Limit))
	if closeErr := file.Close(); err == nil {
		err = closeErr
	}
	if err != nil {
		_ = os.Remove(req.Path)
		if errors.Is(err, provider.ErrAttachmentTooLarge) {
			return nil, "too_large"
		}
		return nil, "request_failed"
	}
	return struct {
		MimeType string `json:"mimeType"`
		Bytes    int64  `json:"bytes"`
	}{mime, progress.received}, ""
}

// progressWriter tells Visk how far a save has come, a few times a second at
// most, so the player can show it.
type progressWriter struct {
	w        io.Writer
	path     string
	total    int64
	received int64
	reported time.Time
	write    func(any) error
}

func (p *progressWriter) Write(chunk []byte) (int, error) {
	n, err := p.w.Write(chunk)
	p.received += int64(n)
	if p.write != nil && p.total > 0 && time.Since(p.reported) >= 250*time.Millisecond {
		p.reported = time.Now()
		_ = p.write(progressEvent{"progress", progressData{p.path, p.received, p.total}})
	}
	return n, err
}

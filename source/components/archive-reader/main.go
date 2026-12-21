package main

import (
	"archive/tar"
	"bufio"
	"encoding/binary"
	"errors"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"

	rar "github.com/nwaples/rardecode/v2"
)

const (
	needPassword  = 10
	wrongPassword = 11
	tooLarge      = 12
	unsupported   = 13
	invalid       = 14
	maxEntries    = 60000
	maxNameBytes  = 4 << 20
	maxImage      = 512 << 20
)

var limitError = errors.New("IppView archive limit")
var typeError = errors.New("IppView unsupported archive entry")

type entry struct {
	name      string
	size      int64
	encrypted bool
	solid     bool
	file      bool
}

type archiveReader interface {
	io.Reader
	next() (entry, error)
	close()
}

type rarReader struct{ *rar.ReadCloser }

func (r rarReader) next() (entry, error) {
	h, err := r.Next()
	if err != nil {
		return entry{}, err
	}
	return entry{h.Name, h.UnPackedSize, h.Encrypted, h.Solid,
		!h.IsDir && h.LinkType == rar.LinkTypeNone && h.Mode().IsRegular() && !h.UnKnownSize}, nil
}
func (r rarReader) close() { r.Close() }

type tarReader struct {
	*tar.Reader
	f *os.File
}

func (r tarReader) next() (entry, error) {
	h, err := r.Next()
	if err != nil {
		return entry{}, err
	}
	return entry{h.Name, h.Size, false, false, h.Typeflag == tar.TypeReg || h.Typeflag == tar.TypeRegA}, nil
}
func (r tarReader) close() { r.f.Close() }

func open(path, password string, dictionary int64) (archiveReader, error) {
	if strings.EqualFold(filepath.Ext(path), ".tar") {
		f, err := os.Open(path)
		if err != nil {
			return nil, err
		}
		return tarReader{tar.NewReader(f), f}, nil
	}
	options := []rar.Option{rar.MaxDictionarySize(dictionary)}
	if password != "" {
		options = append(options, rar.Password(password))
	}
	r, err := rar.OpenReader(path, options...)
	if err != nil {
		return nil, err
	}
	return rarReader{r}, nil
}

func list(r archiveReader, w io.Writer) error {
	totalNames := 0
	for index := 0; ; index++ {
		page, err := r.next()
		if err == io.EOF {
			return nil
		}
		if err != nil {
			return err
		}
		if index >= maxEntries {
			return limitError
		}
		if !page.file || page.size <= 0 || page.name == "" {
			continue
		}
		totalNames += len(page.name)
		if len(page.name) > 65535 || totalNames > maxNameBytes {
			return limitError
		}
		var record [15]byte
		binary.LittleEndian.PutUint32(record[:4], uint32(index))
		binary.LittleEndian.PutUint64(record[4:12], uint64(page.size))
		binary.LittleEndian.PutUint16(record[12:14], uint16(len(page.name)))
		if page.encrypted {
			record[14] |= 1
		}
		if page.solid {
			record[14] |= 2
		}
		if _, err = w.Write(record[:]); err != nil {
			return err
		}
		if _, err = io.WriteString(w, page.name); err != nil {
			return err
		}
	}
}

type boundedOutput struct {
	w         io.Writer
	remaining int64
}

func (out *boundedOutput) Write(bytes []byte) (int, error) {
	if int64(len(bytes)) > out.remaining {
		return 0, limitError
	}
	n, err := out.w.Write(bytes)
	out.remaining -= int64(n)
	return n, err
}

func extract(r archiveReader, w io.Writer, start, index, sizeLimit int64) error {
	if index < start || index >= maxEntries || sizeLimit <= 0 || sizeLimit > maxImage {
		return limitError
	}
	for current := start; current <= index; current++ {
		page, err := r.next()
		if err != nil {
			return err
		}
		if current != index {
			continue
		}
		if !page.file || page.size <= 0 {
			return typeError
		}
		if page.size > sizeLimit {
			return limitError
		}
		destination := &boundedOutput{w: w, remaining: page.size}
		// rardecode's WriteTo verifies the entry checksum and emits decoded blocks directly.
		if _, err = io.Copy(destination, r); err != nil {
			return err
		}
		if destination.remaining != 0 {
			return io.ErrUnexpectedEOF
		}
		return nil
	}
	return typeError
}

// A chapter needs only layout hints. Walk solid archives once and retain no pixels.
func prefixes(r archiveReader, w io.Writer) error {
	for index := 0; ; index++ {
		page, err := r.next()
		if err == io.EOF {
			return nil
		}
		if err != nil {
			return err
		}
		if index >= maxEntries {
			return limitError
		}
		if !page.file || page.size <= 0 || page.size > 128<<20 {
			continue
		}
		switch strings.ToLower(filepath.Ext(page.name)) {
		case ".jpg", ".jpeg", ".jpe", ".jfif", ".png", ".apng", ".webp", ".avif", ".avifs":
		default:
			continue
		}
		size := min(page.size, 256<<10)
		var header [8]byte
		binary.LittleEndian.PutUint32(header[:4], uint32(index))
		binary.LittleEndian.PutUint32(header[4:], uint32(size))
		if _, err = w.Write(header[:]); err != nil {
			return err
		}
		if _, err = io.CopyN(w, r, size); err != nil {
			return err
		}
	}
}

func operate(args []string, password string) error {
	if len(args) != 3 && len(args) != 5 && len(args) != 7 {
		return typeError
	}
	dictionary, err := strconv.ParseInt(args[2], 10, 64)
	if err != nil || dictionary < 1<<20 || dictionary > 128<<20 {
		return limitError
	}
	r, err := open(args[1], password, dictionary)
	if err != nil {
		return err
	}
	defer r.close()
	output := bufio.NewWriterSize(os.Stdout, 64<<10)
	switch {
	case args[0] == "list" && len(args) == 3:
		err = list(r, output)
	case args[0] == "prefixes" && len(args) == 3:
		err = prefixes(r, output)
	case args[0] == "read" && len(args) == 5:
		index, errIndex := strconv.ParseInt(args[3], 10, 64)
		size, errSize := strconv.ParseInt(args[4], 10, 64)
		if errIndex != nil || errSize != nil {
			return typeError
		}
		err = extract(r, output, 0, index, size)
	case args[0] == "readpair" && len(args) == 7:
		index, e1 := strconv.ParseInt(args[3], 10, 64)
		size, e2 := strconv.ParseInt(args[4], 10, 64)
		next, e3 := strconv.ParseInt(args[5], 10, 64)
		nextSize, e4 := strconv.ParseInt(args[6], 10, 64)
		const pairLimit = 8 << 20
		if e1 != nil || e2 != nil || e3 != nil || e4 != nil || index < 0 || index >= maxEntries ||
			next <= index || next > index+4 || next >= maxEntries ||
			size <= 0 || size >= pairLimit || nextSize <= 0 || nextSize > pairLimit-size {
			return limitError
		}
		if err = extract(r, output, 0, index, size); err != nil {
			return err
		}
		// A verified first entry remains usable if the speculative entry fails later.
		if err = output.WriteByte(0xa5); err != nil {
			return err
		}
		if err = output.Flush(); err != nil {
			return err
		}
		err = extract(r, output, index+1, next, nextSize)
	default:
		return typeError
	}
	if err != nil {
		return err
	}
	return output.Flush()
}

func exitCode(err error, hasPassword bool) int {
	switch {
	case err == nil:
		return 0
	case errors.Is(err, rar.ErrBadPassword):
		return wrongPassword
	case errors.Is(err, rar.ErrArchiveEncrypted) || errors.Is(err, rar.ErrArchivedFileEncrypted):
		if hasPassword {
			return wrongPassword
		}
		return needPassword
	case errors.Is(err, limitError) || errors.Is(err, rar.ErrDictionaryTooLarge) || errors.Is(err, rar.ErrPlatformIntSize):
		return tooLarge
	case errors.Is(err, typeError) || errors.Is(err, rar.ErrUnknownVersion):
		return unsupported
	default:
		return invalid
	}
}

func main() {
	password, err := io.ReadAll(io.LimitReader(os.Stdin, 1021))
	if err != nil || len(password) > 1020 {
		os.Exit(invalid)
	}
	result := exitCode(operate(os.Args[1:], string(password)), len(password) != 0)
	clear(password)
	os.Exit(result)
}

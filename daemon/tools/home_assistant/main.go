package main

import (
	"archive/tar"
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"path"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"time"

	"github.com/google/go-containerregistry/pkg/name"
	v1 "github.com/google/go-containerregistry/pkg/v1"
	"github.com/google/go-containerregistry/pkg/v1/mutate"
	"github.com/google/go-containerregistry/pkg/v1/remote"
	"github.com/ulikunitz/xz"
)

const (
	stableURL   = "https://version.home-assistant.io/stable.json"
	termuxURL   = "https://packages.termux.dev/apt/termux-main/"
	termuxIndex = "dists/stable/main/binary-aarch64/Packages"
	maxDownload = 4 << 20
	maxRootFS   = 4 << 30
	// A stalled connection fails after this long without a single byte; the whole run has a
	// generous overall limit because the image is several hundred MB on home Wi-Fi.
	readIdleTimeout = 90 * time.Second
	checkTimeout    = 3 * time.Minute
	stageTimeout    = 2 * time.Hour
)

var stableVersion = regexp.MustCompile(`^[0-9]+\.[0-9]+\.[0-9]+$`)

type release struct {
	Version string `json:"version"`
	Digest  string `json:"digest"`
	Source  string `json:"source"`
}

type fileRule struct {
	pattern *regexp.Regexp // path inside the package, below the Termux prefix
	dest    string
}

type packageSpec struct {
	name, path, sha string
	files           []fileRule
}

// Pinned, checksum-verified Termux packages. Termux keeps only the current version of each
// package, so when a pinned file disappears the current one is taken from the repository index
// (it still has to match the SHA-256 listed there).
var bootstrap = []packageSpec{
	{"proot", "pool/main/p/proot/proot_5.1.107.104_aarch64.deb", "deecd14c8f2e05f2235d9edddc211ba288033091e10dbc06c0619a5af6f064db",
		[]fileRule{{regexp.MustCompile(`^bin/proot$`), "proot"}, {regexp.MustCompile(`^libexec/proot/loader$`), "loader"}}},
	{"libtalloc", "pool/main/libt/libtalloc/libtalloc_2.5.0_aarch64.deb", "556591f43bb773ad8777e1a29522640866a55f95dab71914418b94a8c58ad5a7",
		[]fileRule{{regexp.MustCompile(`^lib/libtalloc\.so\.2\.[0-9]+\.[0-9]+$`), "libtalloc.so.2"}}},
	{"libandroid-shmem", "pool/main/liba/libandroid-shmem/libandroid-shmem_0.7_aarch64.deb", "0da3a24d558b93c92bcf8d611e0826a99ff96e396b148e6cdf33b47c47c57ff6",
		[]fileRule{{regexp.MustCompile(`^lib/libandroid-shmem\.so$`), "libandroid-shmem.so"}}},
}

var sha256Hex = regexp.MustCompile(`^[0-9a-f]{64}$`)

type httpStatusError struct {
	host string
	code int
}

func (e *httpStatusError) Error() string {
	return fmt.Sprintf("%s returned HTTP %d", e.host, e.code)
}

func isNotFound(err error) bool {
	var status *httpStatusError
	return errors.As(err, &status) && (status.code == http.StatusNotFound || status.code == http.StatusGone)
}

// findPackage returns the pool path and SHA-256 of a package from an APT Packages index.
func findPackage(index []byte, name string) (string, string, error) {
	text := strings.ReplaceAll(string(index), "\r\n", "\n")
	for _, stanza := range strings.Split(text, "\n\n") {
		var pkg, filename, sum string
		for _, line := range strings.Split(stanza, "\n") {
			key, value, ok := strings.Cut(line, ":")
			if !ok {
				continue
			}
			value = strings.TrimSpace(value)
			switch key {
			case "Package":
				pkg = value
			case "Filename":
				filename = value
			case "SHA256":
				sum = strings.ToLower(value)
			}
		}
		if pkg != name {
			continue
		}
		if !strings.HasPrefix(filename, "pool/") || strings.Contains(filename, "..") || !sha256Hex.MatchString(sum) {
			return "", "", fmt.Errorf("invalid index entry for %s", name)
		}
		return filename, sum, nil
	}
	return "", "", fmt.Errorf("%s is missing from the Termux index", name)
}

func fetch(ctx context.Context, client *http.Client, url string) ([]byte, error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, url, nil)
	if err != nil {
		return nil, err
	}
	resp, err := client.Do(req)
	if err != nil {
		return nil, err
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return nil, &httpStatusError{req.URL.Hostname(), resp.StatusCode}
	}
	body, err := io.ReadAll(io.LimitReader(resp.Body, maxDownload+1))
	if len(body) > maxDownload {
		return nil, errors.New("response exceeded size limit")
	}
	return body, err
}

func latest(ctx context.Context, client *http.Client, transport http.RoundTripper) (release, v1.Image, error) {
	body, err := fetch(ctx, client, stableURL)
	if err != nil {
		return release{}, nil, fmt.Errorf("read Home Assistant stable channel: %w", err)
	}
	var channel struct {
		HomeAssistant struct {
			Default string `json:"default"`
		} `json:"homeassistant"`
	}
	if err = json.Unmarshal(body, &channel); err != nil {
		return release{}, nil, err
	}
	version := channel.HomeAssistant.Default
	if !stableVersion.MatchString(version) {
		return release{}, nil, errors.New("the stable channel did not return a release version")
	}
	var attempts []error
	for _, registry := range []string{"ghcr.io/home-assistant/home-assistant", "index.docker.io/homeassistant/home-assistant"} {
		img, err := arm64Image(ctx, transport, registry+":"+version)
		if err != nil {
			attempts = append(attempts, err)
			continue
		}
		digest, err := img.Digest()
		if err != nil {
			attempts = append(attempts, err)
			continue
		}
		return release{Version: version, Digest: digest.String(), Source: registry}, img, nil
	}
	return release{}, nil, fmt.Errorf("resolve Home Assistant %s ARM64 image: %w", version, errors.Join(attempts...))
}

func arm64Image(ctx context.Context, transport http.RoundTripper, source string) (v1.Image, error) {
	ref, err := name.ParseReference(source, name.StrictValidation)
	if err != nil {
		return nil, err
	}
	img, err := remote.Image(ref, remote.WithContext(ctx), remote.WithTransport(transport),
		remote.WithPlatform(v1.Platform{OS: "linux", Architecture: "arm64"}))
	if err != nil {
		return nil, err
	}
	cfg, err := img.ConfigFile()
	if err != nil {
		return nil, err
	}
	if cfg.Architecture != "arm64" || cfg.OS != "linux" {
		return nil, fmt.Errorf("%s did not resolve to linux/arm64", source)
	}
	return img, nil
}

func debData(body []byte) (io.Reader, error) {
	if !bytes.HasPrefix(body, []byte("!<arch>\n")) {
		return nil, errors.New("invalid DEB archive")
	}
	body = body[8:]
	for len(body) >= 60 {
		header := body[:60]
		if string(header[58:60]) != "`\n" {
			return nil, errors.New("invalid DEB member")
		}
		size, err := strconv.Atoi(strings.TrimSpace(string(header[48:58])))
		body = body[60:]
		if err != nil || size < 0 || size+(size%2) > len(body) {
			return nil, errors.New("invalid DEB member size")
		}
		if strings.TrimSuffix(strings.TrimSpace(string(header[:16])), "/") == "data.tar.xz" {
			return xz.NewReader(bytes.NewReader(body[:size]))
		}
		body = body[size+(size%2):]
	}
	return nil, errors.New("data.tar.xz missing from DEB")
}

func fetchVerified(ctx context.Context, client *http.Client, path, want string) ([]byte, error) {
	body, err := fetch(ctx, client, termuxURL+path)
	if err != nil {
		return nil, err
	}
	sum := sha256.Sum256(body)
	if hex.EncodeToString(sum[:]) != want {
		return nil, fmt.Errorf("checksum mismatch: %s", filepath.Base(path))
	}
	return body, nil
}

// fetchPackage downloads the pinned package; only a 404/410 (never a checksum mismatch) falls
// back to the version currently listed in the Termux index.
func fetchPackage(ctx context.Context, client *http.Client, pkg packageSpec, index *[]byte) ([]byte, error) {
	body, err := fetchVerified(ctx, client, pkg.path, pkg.sha)
	if err == nil || !isNotFound(err) {
		return body, err
	}
	if *index == nil {
		if *index, err = fetch(ctx, client, termuxURL+termuxIndex); err != nil {
			return nil, fmt.Errorf("read Termux index: %w", err)
		}
	}
	path, sum, err := findPackage(*index, pkg.name)
	if err != nil {
		return nil, err
	}
	fmt.Fprintf(os.Stderr, "Pinned %s is gone from Termux, using %s\n", filepath.Base(pkg.path), filepath.Base(path))
	return fetchVerified(ctx, client, path, sum)
}

func selectFile(pkg packageSpec, name string) (string, bool) {
	for _, rule := range pkg.files {
		if rule.pattern.MatchString(name) {
			return rule.dest, true
		}
	}
	return "", false
}

func installBootstrap(ctx context.Context, client *http.Client, stage string) error {
	const prefix = "data/data/com.termux/files/usr/"
	var index []byte
	for _, pkg := range bootstrap {
		body, err := fetchPackage(ctx, client, pkg, &index)
		if err != nil {
			return err
		}
		data, err := debData(body)
		if err != nil {
			return err
		}
		tr := tar.NewReader(data)
		found := 0
		for {
			h, err := tr.Next()
			if errors.Is(err, io.EOF) {
				break
			}
			if err != nil {
				return err
			}
			file := strings.TrimPrefix(path.Clean(h.Name), prefix)
			dest, selected := selectFile(pkg, file)
			if !selected || h.Typeflag != tar.TypeReg {
				continue
			}
			content, err := io.ReadAll(io.LimitReader(tr, maxDownload+1))
			if err != nil {
				return err
			}
			if len(content) > maxDownload {
				return errors.New("bootstrap file exceeded size limit")
			}
			if err = os.WriteFile(filepath.Join(stage, dest), content, 0o700); err != nil {
				return err
			}
			found++
		}
		if found != len(pkg.files) {
			return fmt.Errorf("required files missing from %s", filepath.Base(pkg.path))
		}
	}
	return nil
}

type hardLink struct{ name, target string }

func extractRoot(reader io.Reader, path string) error {
	if err := os.Mkdir(path, 0o700); err != nil {
		return err
	}
	root, err := os.OpenRoot(path)
	if err != nil {
		return err
	}
	defer root.Close()
	tr := tar.NewReader(reader)
	var links []hardLink
	var extracted int64
	for {
		h, err := tr.Next()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			return err
		}
		entry := filepath.Clean(h.Name)
		if entry == "." {
			continue
		}
		if !filepath.IsLocal(entry) {
			return fmt.Errorf("invalid root filesystem path: %q", h.Name)
		}
		if err = root.MkdirAll(filepath.Dir(entry), 0o700); err != nil {
			return err
		}
		switch h.Typeflag {
		case tar.TypeDir:
			err = root.MkdirAll(entry, 0o700)
		case tar.TypeReg:
			if h.Size < 0 || h.Size > maxRootFS-extracted {
				return errors.New("Home Assistant filesystem exceeded size limit")
			}
			extracted += h.Size
			err = extractFile(root, entry, tr, h.Size, os.FileMode(h.Mode)&0o700|0o600)
		case tar.TypeSymlink:
			err = root.Symlink(h.Linkname, entry)
		case tar.TypeLink:
			target := filepath.Clean(h.Linkname)
			if !filepath.IsLocal(target) {
				return fmt.Errorf("invalid hard link target: %q", h.Linkname)
			}
			links = append(links, hardLink{entry, target})
		case tar.TypeChar, tar.TypeBlock, tar.TypeFifo:
			// PRoot binds the devices it needs at launch.
		default:
			return fmt.Errorf("unsupported tar entry type %d: %s", h.Typeflag, entry)
		}
		if err != nil {
			return fmt.Errorf("extract %s: %w", entry, err)
		}
	}
	for len(links) != 0 {
		remaining := links[:0]
		for _, link := range links {
			if err := root.Link(link.target, link.name); err != nil {
				if !errors.Is(err, os.ErrNotExist) {
					return fmt.Errorf("restore hard link %s: %w", link.name, err)
				}
				remaining = append(remaining, link)
			}
		}
		if len(remaining) == len(links) {
			return errors.New("could not restore hard links")
		}
		links = remaining
	}
	return nil
}

func extractFile(root *os.Root, name string, reader io.Reader, size int64, mode os.FileMode) error {
	file, err := root.OpenFile(name, os.O_WRONLY|os.O_CREATE|os.O_EXCL, mode)
	if err != nil {
		return err
	}
	_, copyErr := io.CopyN(file, reader, size)
	return errors.Join(copyErr, file.Close())
}

func stageImage(ctx context.Context, client *http.Client, path string, rel release, img v1.Image) error {
	if err := installBootstrap(ctx, client, path); err != nil {
		return fmt.Errorf("install PRoot bootstrap: %w", err)
	}
	fmt.Fprintln(os.Stderr, "Extracting", rel.Version, rel.Digest)
	stream := mutate.Extract(img)
	defer stream.Close()
	if err := extractRoot(stream, filepath.Join(path, "ha-root")); err != nil {
		return fmt.Errorf("extract Home Assistant: %w", err)
	}
	version, err := readInstalledVersion(path)
	if err != nil || version != rel.Version {
		return fmt.Errorf("expected Home Assistant %s, extracted %q", rel.Version, version)
	}
	return writeRelease(filepath.Join(path, "release.json"), rel)
}

func readInstalledVersion(runtimeDir string) (string, error) {
	matches, err := filepath.Glob(filepath.Join(runtimeDir, "ha-root", "usr/local/lib", "python*", "site-packages", "homeassistant-*.dist-info", "METADATA"))
	if err != nil || len(matches) != 1 {
		return "", errors.New("could not identify the installed Home Assistant version")
	}
	name := filepath.Base(filepath.Dir(matches[0]))
	version := strings.TrimSuffix(strings.TrimPrefix(name, "homeassistant-"), ".dist-info")
	if !stableVersion.MatchString(version) {
		return "", errors.New("unexpected installed Home Assistant version")
	}
	return version, nil
}

func writeRelease(path string, value release) error {
	data, err := json.Marshal(value)
	if err != nil {
		return err
	}
	tmp, err := os.CreateTemp(filepath.Dir(path), ".release-*")
	if err != nil {
		return err
	}
	defer os.Remove(tmp.Name())
	_, writeErr := tmp.Write(data)
	if err := errors.Join(writeErr, tmp.Close()); err != nil {
		return err
	}
	return os.Rename(tmp.Name(), path)
}

func run() error {
	if len(os.Args) != 3 || (os.Args[1] != "check" && os.Args[1] != "stage") {
		return errors.New("usage: openstation-ha-installer check FILE | stage DIRECTORY")
	}
	limit := checkTimeout
	if os.Args[1] == "stage" {
		limit = stageTimeout
	}
	ctx, cancel := context.WithTimeout(context.Background(), limit)
	defer cancel()
	transport := http.DefaultTransport.(*http.Transport).Clone()
	transport.Proxy = nil
	dialer := &net.Dialer{Timeout: 12 * time.Second, KeepAlive: 30 * time.Second}
	transport.DialContext = func(ctx context.Context, network, address string) (net.Conn, error) {
		conn, err := dialer.DialContext(ctx, network, address)
		if err != nil {
			return nil, err
		}
		return &idleConn{Conn: conn, idle: readIdleTimeout}, nil
	}
	transport.ResponseHeaderTimeout = 30 * time.Second
	client := &http.Client{Transport: transport, Timeout: 45 * time.Second}
	rel, img, err := latest(ctx, client, transport)
	if err != nil {
		return err
	}
	if os.Args[1] == "check" {
		return writeRelease(os.Args[2], rel)
	}
	return stageImage(ctx, client, os.Args[2], rel, img)
}

// idleConn fails a read that receives nothing for `idle`, so a stalled download ends with an
// error instead of hanging until the overall deadline.
type idleConn struct {
	net.Conn
	idle time.Duration
}

func (c *idleConn) Read(b []byte) (int, error) {
	if err := c.Conn.SetReadDeadline(time.Now().Add(c.idle)); err != nil {
		return 0, err
	}
	return c.Conn.Read(b)
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

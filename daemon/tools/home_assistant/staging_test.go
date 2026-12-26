package main

import (
	"archive/tar"
	"bytes"
	"context"
	"crypto/sha256"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"runtime"
	"testing"

	"github.com/ulikunitz/xz"
)

type roundTripFunc func(*http.Request) (*http.Response, error)

func (fn roundTripFunc) RoundTrip(req *http.Request) (*http.Response, error) { return fn(req) }

func TestBootstrapRequiresEachDestination(t *testing.T) {
	const prefix = "data/data/com.termux/files/usr/"
	old := bootstrap
	defer func() { bootstrap = old }()
	for _, tc := range []struct {
		name          string
		first, second string
		size          int64
		valid         bool
	}{
		{"absolute", "/" + prefix + "bin/proot", "/" + prefix + "libexec/proot/loader", 4, true},
		{"both", "./" + prefix + "bin/proot", prefix + "libexec/proot/loader", 4, true},
		{"duplicate", prefix + "bin/proot", prefix + "bin/proot", 4, false},
		{"wrong-prefix", "bin/proot", "libexec/proot/loader", 4, false},
		{"empty", prefix + "bin/proot", prefix + "libexec/proot/loader", 0, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			body := makeTar(t, tar.Header{Name: tc.first, Typeflag: tar.TypeReg, Size: 4}, tar.Header{Name: tc.second, Typeflag: tar.TypeReg, Size: tc.size})
			var payload, deb bytes.Buffer
			writer, err := xz.NewWriter(&payload)
			if err != nil {
				t.Fatal(err)
			}
			if _, err = io.Copy(writer, body); err != nil {
				t.Fatal(err)
			}
			if err = writer.Close(); err != nil {
				t.Fatal(err)
			}
			fmt.Fprintf(&deb, "!<arch>\n%-16s%-12d%-6d%-6d%-8d%-10d\x60\n", "data.tar.xz/", 0, 0, 0, 644, payload.Len())
			deb.Write(payload.Bytes())
			if payload.Len()%2 != 0 {
				deb.WriteByte('\n')
			}
			pkg := old[0]
			pkg.sha = fmt.Sprintf("%x", sha256.Sum256(deb.Bytes()))
			bootstrap = []packageSpec{pkg}
			client := &http.Client{Transport: roundTripFunc(func(r *http.Request) (*http.Response, error) {
				return &http.Response{StatusCode: 200, Body: io.NopCloser(bytes.NewReader(deb.Bytes()))}, nil
			})}
			stage := t.TempDir()
			err = installBootstrap(context.Background(), client, stage)
			if (err == nil) != tc.valid {
				t.Fatalf("valid=%t, err=%v", tc.valid, err)
			}
			if tc.valid {
				for _, dest := range []string{"proot", "loader"} {
					if data, err := os.ReadFile(filepath.Join(stage, dest)); err != nil || string(data) != "xxxx" {
						t.Fatalf("missing %s: %v", dest, err)
					}
				}
			}
		})
	}
}

func TestStageNeverOverwritesOccupiedDirectory(t *testing.T) {
	dir := t.TempDir()
	marker := filepath.Join(dir, "proot")
	if err := os.WriteFile(marker, []byte("existing"), 0600); err != nil {
		t.Fatal(err)
	}
	requested := false
	mock := roundTripFunc(func(*http.Request) (*http.Response, error) {
		requested = true
		return nil, fmt.Errorf("unexpected request")
	})
	err := stageImage(context.Background(), &http.Client{Transport: mock}, mock, dir, []release{{Version: "1.2.3"}})
	if err == nil || requested {
		t.Fatalf("staging did not stop before bootstrap: %v", err)
	}
	if content, err := os.ReadFile(marker); err != nil || string(content) != "existing" {
		t.Fatal("pre-existing file changed")
	}
}

func TestVersionInLiteralStageDirectory(t *testing.T) {
	dir := filepath.Join(t.TempDir(), "stage[1]")
	info := filepath.Join(dir, "ha-root", "usr", "local", "lib", "python3.14", "site-packages", "homeassistant-2026.1.1.dist-info")
	if err := os.MkdirAll(info, 0700); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(info, "METADATA"), []byte("Name: homeassistant"), 0600); err != nil {
		t.Fatal(err)
	}
	if v, err := readInstalledVersion(dir); err != nil || v != "2026.1.1" {
		t.Fatalf("version=%q, err=%v", v, err)
	}
}

func TestProbeRejectsInterruptedDownload(t *testing.T) {
	short := bytes.NewReader([]byte("abcd"))
	if rate := sampleThroughput(short, 10); rate != 0 {
		t.Fatalf("truncated sample scored %f", rate)
	}
	if rate := sampleThroughput(bytes.NewReader([]byte("small")), 5); rate <= 0 {
		t.Fatalf("complete short layer scored %f", rate)
	}
}

func TestDirectoryAliasMerge(t *testing.T) {
	for _, target := range []string{"usr/lib", "/usr/lib"} {
		dir := t.TempDir()
		root, err := os.OpenRoot(dir)
		if err != nil {
			t.Fatal(err)
		}
		defer root.Close()
		for _, p := range []string{"lib/plugins", "usr/lib/plugins"} {
			if err := root.MkdirAll(p, 0700); err != nil {
				t.Fatal(err)
			}
		}
		for _, p := range []string{"lib/plugins/new", "usr/lib/plugins/base"} {
			if err := root.WriteFile(p, []byte("file"), 0600); err != nil {
				t.Fatal(err)
			}
		}
		if err := prepareDirectoryAlias(root, "lib", target); err != nil {
			t.Fatal(err)
		}
		for _, p := range []string{"usr/lib/plugins/new", "usr/lib/plugins/base"} {
			if _, err := root.Stat(p); err != nil {
				t.Fatal(err)
			}
		}
		if _, err := root.Stat("lib"); !os.IsNotExist(err) {
			t.Fatalf("alias path still occupied: %v", err)
		}
	}
}

func TestDirectoryAliasCannotReplaceFiles(t *testing.T) {
	for _, target := range []string{"usr/lib", "../../outside", "/not-in-image", "lib", "lib/nested"} {
		root, err := os.OpenRoot(t.TempDir())
		if err != nil {
			t.Fatal(err)
		}
		defer root.Close()
		for _, p := range []string{"lib/nested", "usr/lib"} {
			if err := root.MkdirAll(p, 0700); err != nil {
				t.Fatal(err)
			}
		}
		for _, p := range []string{"lib/sample", "usr/lib/sample"} {
			if err := root.WriteFile(p, []byte(p), 0600); err != nil {
				t.Fatal(err)
			}
		}
		if err := prepareDirectoryAlias(root, "lib", target); err == nil {
			t.Fatalf("accepted unsafe or conflicting alias %s", target)
		}
		for _, p := range []string{"lib/sample", "usr/lib/sample"} {
			if b, err := root.ReadFile(p); err != nil || string(b) != p {
				t.Fatalf("changed %q", p)
			}
		}
	}
}

func TestAliasInLayeredArchive(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("requires POSIX directory symlinks")
	}
	for _, first := range []bool{false, true} {
		link := tar.Header{Name: "lib", Typeflag: tar.TypeSymlink, Linkname: "usr/lib"}
		file := tar.Header{Name: "lib/upper.so", Typeflag: tar.TypeReg, Size: 2}
		if first {
			link, file = file, link
		}
		archive := makeTar(t, link, file, tar.Header{Name: "usr/lib/base.so", Typeflag: tar.TypeReg, Size: 1})
		dir := filepath.Join(t.TempDir(), "root")
		if err := extractRoot(archive, dir); err != nil {
			t.Fatal(err)
		}
		for _, name := range []string{"usr/lib/upper.so", "lib/base.so"} {
			if _, err := os.Stat(filepath.Join(dir, name)); err != nil {
				t.Fatal(err)
			}
		}
	}
}

# Vork Go SDK (`git.casa.kk/Cpp/klib/sdk/go` 3.2.1)

Zero-dependency Go client and high-level store for the `vork-http` REST/JSON
bridge. Only the Go standard library is used (`net/http`, `encoding/json`).

```go
package main

import (
	"fmt"
	"os"
	"time"

	vork "git.casa.kk/Cpp/klib/sdk/go"
)

func main() {
	client, err := vork.NewClient("http://127.0.0.1:8085",
		vork.WithToken(os.Getenv("VORK_HTTP_TOKEN")),
		vork.WithVault("my_service"),
	)
	if err != nil {
		panic(err)
	}
	if _, err := client.CreateTable("sessions"); err != nil {
		panic(err)
	}
	if _, err := client.Put("sessions", "node_pos", vork.R3{10.5, -3.2, 42.0}); err != nil {
		panic(err)
	}
	if _, err := client.CaptureMoment("sessions", "start_snap", "startup"); err != nil {
		panic(err)
	}
	pos, _ := client.Get("sessions", "node_pos")
	fmt.Println(pos) // [10.5 -3.2 42]

	// Cluster diagnostics and overlay administration.
	status, _ := client.ClusterStatus()
	targeted, _ := client.ClusterSync()
	fmt.Println(status.WriteMode, targeted)
	_, _ = client.MountOverlay("prod_view", "work", "prod")
	_, _ = client.MergeOverlay("prod_view", "")

	store := vork.NewStore("", vork.WithToken(os.Getenv("VORK_HTTP_TOKEN")))
	_, _ = store.PutRow("users", "alice", map[string]any{"name": "Alice", "active": true})
	rows, _ := store.QueryRows("users", vork.WithPrefix("a"))
	fmt.Println(rows)
	_ = store.SetCache("k1", map[string]any{"value": 1}, "cache")
	if cached, ok := store.GetCache("k1", 15*time.Minute); ok {
		fmt.Println(cached)
	}
}
```

Authentication resolves `WithToken`, then `VORK_HTTP_TOKEN` / `KLIB_HTTP_TOKEN`,
then the token file (default `/etc/vorkd/http.token`). Tokens must contain at
least 32 characters.

Run the integration tests against a live `vork-http` instance:

```bash
VORK_HTTP_URL=http://127.0.0.1:8085 VORK_HTTP_TOKEN=... go test ./...
```

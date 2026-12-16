// One userspace WireGuard interface per profile. Only the authenticated
// loopback listener goes to the server, over a private pipe. No system routes.
package main

import (
	"crypto/rand"
	"errors"
	"fmt"
	"io"
	"log"
	"net"
	"os"
	"strings"

	"github.com/go-ini/ini"
	"github.com/things-go/go-socks5"
	"github.com/windtf/wireproxy"
)

// Read only the WireGuard device and peers. Never run configuration hooks,
// follow includes, expand environment references, or create extra listeners.
func parse(data []byte) (*wireproxy.Configuration, error) {
	invalid := errors.New("invalid WireGuard configuration")
	if strings.ContainsAny(string(data), "$%") {
		return nil, invalid
	}
	cfg, err := ini.LoadSources(ini.LoadOptions{Insensitive: true, AllowShadows: true, AllowNonUniqueSections: true}, data)
	if err != nil {
		return nil, invalid
	}
	dev := &wireproxy.DeviceConfig{MTU: 1420}
	if wireproxy.ParseInterface(cfg, dev) != nil || len(dev.Endpoint) == 0 || len(dev.DNS) == 0 || dev.MTU < 576 || dev.MTU > 65535 {
		return nil, invalid
	}
	if wireproxy.ParsePeers(cfg, &dev.Peers) != nil || len(dev.Peers) == 0 {
		return nil, invalid
	}
	for _, peer := range dev.Peers {
		if peer.Endpoint == nil || len(peer.AllowedIPs) == 0 {
			return nil, invalid
		}
	}
	dev.ListenPort = nil // choose a separate UDP port for each profile
	return &wireproxy.Configuration{Device: dev, Resolve: &wireproxy.ResolveConfig{ResolveStrategy: "auto"}}, nil
}

func main() {
	log.SetOutput(io.Discard)
	if len(os.Args) != 2 {
		os.Exit(1)
	}
	// EOF even on server crash. Don't leave a route running in the background.
	go func() { io.Copy(io.Discard, os.Stdin); os.Exit(0) }()
	info, err := os.Stat(os.Args[1])
	if err != nil || !info.Mode().IsRegular() || info.Size() > 65536 {
		os.Exit(1)
	}
	data, err := os.ReadFile(os.Args[1])
	if err != nil {
		os.Exit(1)
	}
	conf, err := parse(data)
	if err != nil {
		os.Exit(1)
	}
	tun, err := wireproxy.StartWireguard(conf, 0)
	if err != nil {
		os.Exit(1)
	}
	listener, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		os.Exit(1)
	}
	password := rand.Text()
	server := socks5.NewServer(socks5.WithDial(tun.Tnet.DialContext), socks5.WithResolver(tun),
		socks5.WithRule(&socks5.PermitCommand{EnableConnect: true}),
		socks5.WithAuthMethods([]socks5.Authenticator{socks5.UserPassAuthenticator{
			Credentials: socks5.StaticCredentials{"airside": password},
		}}))
	fmt.Printf("socks5://airside:%s@%s", password, listener.Addr())
	os.Stdout.Close()
	if server.Serve(listener) != nil {
		os.Exit(1)
	}
}

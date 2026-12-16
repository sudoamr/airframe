package main

import (
	"strings"
	"testing"
)

const example = `[Interface]
Address = 10.0.0.2/32
DNS = 10.0.0.1
PrivateKey = AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAE=
[Peer]
PublicKey = AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAI=
Endpoint = 127.0.0.1:51820
AllowedIPs = 0.0.0.0/0
`

func TestDeviceOnly(t *testing.T) {
	config, err := parse([]byte(example + "[Socks5]\nBindAddress = 0.0.0.0:8080\n"))
	if err != nil || len(config.Routines) != 0 || config.Device.DNS[0].String() != "10.0.0.1" {
		t.Fatal("expected only the tunnel device")
	}
	for _, field := range []string{"Address", "DNS", "PrivateKey", "Endpoint", "AllowedIPs", "PublicKey"} {
		if _, err := parse([]byte(strings.Replace(example, field, "Missing", 1))); err == nil {
			t.Errorf("accepted configuration without %s", field)
		}
	}
}

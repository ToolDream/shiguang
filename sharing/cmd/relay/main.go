package main

import (
	"context"
	"flag"
	"io"
	"log"
	"net"
	"os"
	"os/signal"
	"shiguang/sharing/relay"
	"strings"
)

func main() {
	addr := flag.String("listen", ":43753", "中继 TCP 监听地址")
	file := flag.String("admissions", "", "必需：每行一个端点派生的中继准入值（非端点密钥）")
	flag.Parse()
	if *file == "" {
		log.Fatal("未配置 -admissions，拒绝启动匿名中继")
	}
	f, e := os.Open(*file)
	if e != nil {
		log.Fatal("无法打开准入文件")
	}
	b, e := io.ReadAll(io.LimitReader(f, 4097))
	f.Close()
	if e != nil || len(b) > 4096 {
		log.Fatal("无法读取准入文件或文件过长")
	}
	permits := strings.Fields(string(b))
	l, e := net.Listen("tcp", *addr)
	if e != nil {
		log.Fatal(e)
	}
	ctx, cancel := signal.NotifyContext(context.Background(), os.Interrupt)
	defer cancel()
	log.Printf("拾光中继：%s", l.Addr())
	if e = relay.Serve(ctx, l, permits); ctx.Err() == nil {
		log.Fatal(e)
	}
}

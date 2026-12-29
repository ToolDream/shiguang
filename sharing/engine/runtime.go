package engine

import (
	"context"
	"errors"
	"fmt"
	"net"
	"shiguang/sharing/relay"
	"strconv"
	"strings"
	"sync"
	"time"
)

const port = 43751
const discoveryPort = 43752

type Seen struct {
	Pin, Address string
	At           time.Time
}
type Runtime struct {
	d        *Device
	life     sync.Mutex
	mu       sync.Mutex
	l        net.Listener
	u        *net.UDPConn
	discover bool
	v6       map[int]*net.UDPConn
	ctx      context.Context
	cancel   context.CancelFunc
	wg       sync.WaitGroup
	seen     map[string]Seen
	busy     map[string]bool

	limit          chan struct{}
	discoveryError string
}

func NewRuntime(d *Device) *Runtime {
	return &Runtime{d: d, seen: map[string]Seen{}, busy: map[string]bool{}, limit: make(chan struct{}, 8)}
}
func (r *Runtime) Running() bool { r.mu.Lock(); defer r.mu.Unlock(); return r.l != nil }
func (r *Runtime) address() string {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.l == nil {
		return ""
	}
	return r.l.Addr().String()
}
func (r *Runtime) Start() error { return r.start(":43751", true) }
func (r *Runtime) start(addr string, discover bool) error {
	r.life.Lock()
	defer r.life.Unlock()
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.l != nil {
		return nil
	}
	l, e := net.Listen("tcp", addr)
	if e != nil {
		return e
	}
	ctx, cancel := context.WithCancel(context.Background())
	r.ctx, r.cancel, r.l = ctx, cancel, l
	r.discoveryError = ""
	r.d.enable(true)
	r.discover = discover
	if discover {
		u, e := net.ListenUDP("udp4", &net.UDPAddr{Port: discoveryPort})
		if e == nil {
			r.u = u
			r.readBeacons(u, "")
		}
		r.v6 = map[int]*net.UDPConn{}
		r.refreshV6()
	}

	r.wg.Add(2)
	go func() {
		defer r.wg.Done()
		for {
			c, e := l.Accept()
			if e != nil {
				return
			}
			select {
			case r.limit <- struct{}{}:
			default:
				c.Close()
				continue
			}
			r.wg.Add(1)
			go func() {
				defer r.wg.Done()
				defer func() { <-r.limit }()
				defer c.Close()
				r.d.session(c, false, "incoming", "", "")
			}()
		}
	}()
	go func() {
		defer r.wg.Done()
		t := time.NewTicker(4 * time.Second)
		defer t.Stop()
		for {
			select {
			case <-ctx.Done():
				return
			case <-t.C:
				r.tick()
			}
		}
	}()
	return nil
}

// Transient, link-scoped IPv6 multicast; joins/sends use the actual interface.
var discoveryGroup = net.ParseIP("ff12::5347:1")

func (r *Runtime) readBeacons(u *net.UDPConn, zone string) {
	r.wg.Add(1)
	go func() {
		defer r.wg.Done()
		buf := make([]byte, 128)
		for {
			n, a, e := u.ReadFromUDP(buf)
			if e != nil {
				return
			}
			if a.Zone == "" && a.IP.To4() == nil && a.IP.IsLinkLocalUnicast() {
				a.Zone = zone
			}
			r.beacon(buf[:n], a)
		}
	}()
}
func (r *Runtime) refreshV6() {
	keep := map[int]bool{}
	failed := false
	for _, l := range ipv6Links() {
		if l.iface.Flags&net.FlagMulticast == 0 {
			continue
		}
		idx := l.iface.Index
		keep[idx] = true
		if r.v6[idx] != nil {
			continue
		}
		u, e := net.ListenMulticastUDP("udp6", &l.iface, &net.UDPAddr{IP: discoveryGroup, Port: discoveryPort})
		if e == nil {
			r.v6[idx] = u
			r.readBeacons(u, strconv.Itoa(idx))
		} else {
			failed = true
		}
	}
	for i, u := range r.v6 {
		if !keep[i] {
			u.Close()
			delete(r.v6, i)
		}
	}
	r.discoveryError = ""
	if failed {
		r.discoveryError = "部分 IPv6 接口未能加入发现组，可手动输入本地 IPv6 地址"
	}
	if r.u == nil && len(r.v6) == 0 {
		r.discoveryError = "发现不可用，可手动输入地址"
	}
}
func (r *Runtime) Stop() {
	r.life.Lock()
	defer r.life.Unlock()
	r.mu.Lock()
	if r.l == nil {
		r.mu.Unlock()
		return
	}
	r.cancel()
	r.l.Close()
	r.l = nil
	if r.u != nil {
		r.u.Close()
		r.u = nil
	}
	for _, u := range r.v6 {
		u.Close()
	}
	r.v6 = nil
	r.seen = map[string]Seen{}

	r.mu.Unlock()
	r.d.enable(false)
	r.wg.Wait()
}
func (r *Runtime) beacon(b []byte, addr *net.UDPAddr) {
	if !local(addr.IP) {
		return
	}
	p := strings.Fields(string(b))
	if len(p) != 3 || p[0] != "SG1" || !validID(p[1]) || p[1] == r.d.Pin || p[2] != "43751" {
		return
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	if _, ok := r.seen[p[1]]; !ok && len(r.seen) >= 64 {
		return
	}
	host := addr.IP.String()
	if addr.IP.To4() == nil && addr.IP.IsLinkLocalUnicast() {
		if addr.Zone == "" {
			return
		}
		host += "%" + addr.Zone
	}
	r.seen[p[1]] = Seen{p[1], net.JoinHostPort(host, p[2]), time.Now()}
}
func (r *Runtime) Found() []Seen {
	r.mu.Lock()
	defer r.mu.Unlock()
	v := []Seen{}
	for p, s := range r.seen {
		if time.Since(s.At) > 20*time.Second {
			delete(r.seen, p)
		} else {
			v = append(v, s)
		}
	}
	return v
}
func (r *Runtime) tick() {
	r.d.mu.Lock()
	epoch := r.d.epoch
	peers := make([]Peer, 0, len(r.d.cfg.Peers))
	for _, p := range r.d.cfg.Peers {
		peers = append(peers, p)
	}
	r.d.prune()
	r.d.mu.Unlock()
	r.Found()
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.l == nil {
		return
	}
	msg := []byte(fmt.Sprintf("SG1 %s %d", r.d.Pin, port))
	if r.discover {
		r.refreshV6()
		for i, u := range r.v6 {
			u.WriteToUDP(msg, &net.UDPAddr{IP: discoveryGroup, Zone: strconv.Itoa(i), Port: discoveryPort})
		}
	}
	if r.u != nil {
		for _, ip := range broadcasts(interfaceNets()) {
			r.u.WriteToUDP(msg, &net.UDPAddr{IP: ip, Port: discoveryPort})
		}
	}
	for _, p := range peers {
		r.schedulePeer(p, epoch)
	}
}

// Caller holds r.mu and the listener is active.
func (r *Runtime) schedulePeer(p Peer, epoch uint64) {
	if r.busy[p.Pin] || (p.Mode == "direct" && p.Address == "") {
		return
	}
	if s, ok := r.seen[p.Pin]; p.Mode == "lan" && ok {
		p.Address = s.Address
	}
	r.busy[p.Pin] = true
	r.wg.Add(1)
	go func(ctx context.Context) {
		defer r.wg.Done()
		started := time.Now()
		if err := r.connect(ctx, p); err != nil && ctx.Err() == nil {
			r.d.recordFailure(epoch, p, "", started, err)
		}
		r.mu.Lock()
		delete(r.busy, p.Pin)
		r.mu.Unlock()
	}(r.ctx)
}

func (r *Runtime) retryDelivery(id, pin string) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.l == nil {
		return errors.New("请先开启共享")
	}
	r.d.mu.Lock()
	p := r.d.cfg.Peers[pin]
	grant, epoch := p.audience(), r.d.epoch
	found := false
	for k, it := range r.d.entries {
		if k == "out"+it.ID && it.canOffer(grant) && it.deliveryID(grant) == id {
			found = true
			break
		}
	}
	r.d.mu.Unlock()
	if grant == "" || !found {
		return errors.New("本次投递已暂停或失效，请刷新")
	}
	if p.Mode == "direct" && p.Address == "" {
		return errors.New("等待对方主动连接")
	}
	r.schedulePeer(p, epoch)
	return nil
}

func (r *Runtime) connect(ctx context.Context, p Peer) error {
	var c net.Conn
	var e error
	client := true
	if p.Mode == "relay" {
		c, e = relay.Join(ctx, p.Address, p.Key, r.d.Pin, p.Pin)
		client = r.d.Pin < p.Pin
	} else {
		h, _, _ := net.SplitHostPort(p.Address)
		if p.Mode == "lan" && !onLAN(h) {
			return errors.New("无密钥局域网模式仅限本地子网")
		}
		c, e = (&net.Dialer{Timeout: 3 * time.Second}).DialContext(ctx, "tcp", p.Address)
	}
	if e != nil {
		return e
	}
	defer c.Close()
	end := context.AfterFunc(ctx, func() { c.Close() })
	defer end()
	return r.d.session(c, client, p.Mode, p.Pin, p.Grant)
}
func localAddresses() []string {
	v := []string{}
	for _, n := range interfaceNets() {
		if n.IP.To4() != nil && !n.IP.IsLoopback() {
			v = append(v, net.JoinHostPort(n.IP.String(), strconv.Itoa(port)))
		}
	}
	for _, l := range ipv6Links() {
		for _, n := range l.nets {
			host := n.IP.String()
			if n.IP.IsLinkLocalUnicast() {
				host += "%" + strconv.Itoa(l.iface.Index)
			}
			v = append(v, net.JoinHostPort(host, strconv.Itoa(port)))
		}
	}
	return v
}

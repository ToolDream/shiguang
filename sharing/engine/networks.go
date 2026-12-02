package engine

import (
	"net"
	"runtime"
	"strconv"
	"strings"
	"sync"
)

// Android limits unprivileged netlink dumps. Obtain actual link prefixes from
// ConnectivityManager in the native Activity; never infer /24 from an address.
var mobileLinks struct {
	sync.RWMutex
	nets []*net.IPNet
	v6   []v6Link
}

func parseNetworks(s string) []*net.IPNet {
	var out []*net.IPNet
	for _, v := range strings.Fields(s) {
		ip, n, e := net.ParseCIDR(v)
		if e != nil || (!ip.IsPrivate() && !ip.IsLinkLocalUnicast()) {
			continue
		}
		ones, _ := n.Mask.Size()
		if ones <= 0 {
			continue
		}
		n.IP = ip
		out = append(out, n)
	}
	return out
}
func SetMobileNetworks(s string) {
	// LinkProperties supplies the Android interface name/index even on systems
	// which reject netlink enumeration by unprivileged applications.
	head, cidrs, ok := strings.Cut(s, "|")
	if !ok {
		cidrs = s
	}
	v := parseNetworks(cidrs)
	var links []v6Link
	if ok {
		name, idx, _ := strings.Cut(head, "#")
		index, _ := strconv.Atoi(idx)
		if name != "" && index > 0 {
			ifc := net.Interface{Index: index, Name: name, Flags: net.FlagUp | net.FlagMulticast}
			links = onlyV6(ifc, v)
		}
	}
	mobileLinks.Lock()
	mobileLinks.nets, mobileLinks.v6 = v, links
	mobileLinks.Unlock()
}
func interfaceNets() []*net.IPNet {
	if runtime.GOOS == "android" {
		mobileLinks.RLock()
		defer mobileLinks.RUnlock()
		return mobileLinks.nets
	}
	a, _ := net.InterfaceAddrs()
	var v []*net.IPNet
	for _, s := range a {
		if n, ok := s.(*net.IPNet); ok {
			ones, _ := n.Mask.Size()
			if ones > 0 {
				v = append(v, n)
			}
		}
	}
	return v
}

func broadcasts(links []*net.IPNet) []net.IP {
	var out []net.IP
	seen := map[string]bool{}
	for _, n := range links {
		ip := n.IP.To4()
		ones, bits := n.Mask.Size()
		if ip == nil || (!ip.IsPrivate() && !ip.IsLinkLocalUnicast()) || bits != 32 || ones <= 0 || ones >= 31 {
			continue
		}
		b := make(net.IP, 4)
		for i := range b {
			b[i] = ip[i] | ^n.Mask[i]
		}
		if !seen[b.String()] {
			seen[b.String()] = true
			out = append(out, b)
		}
	}
	return out
}

type v6Link struct {
	iface net.Interface
	nets  []*net.IPNet
}

func onlyV6(iface net.Interface, nets []*net.IPNet) []v6Link {
	var v []*net.IPNet
	for _, n := range nets {
		if n.IP.To4() == nil && (n.IP.IsPrivate() || n.IP.IsLinkLocalUnicast()) {
			v = append(v, n)
		}
	}
	if len(v) == 0 {
		return nil
	}
	return []v6Link{{iface, v}}
}
func ipv6Links() []v6Link {
	if runtime.GOOS == "android" {
		mobileLinks.RLock()
		defer mobileLinks.RUnlock()
		return mobileLinks.v6
	}
	var links []v6Link
	ifs, _ := net.Interfaces()
	for _, iface := range ifs {
		if iface.Flags&net.FlagUp == 0 || iface.Flags&net.FlagLoopback != 0 {
			continue
		}
		var nets []*net.IPNet
		as, _ := iface.Addrs()
		for _, a := range as {
			if n, ok := a.(*net.IPNet); ok {
				nets = append(nets, n)
			}
		}
		links = append(links, onlyV6(iface, nets)...)
	}
	return links
}
func literal(s string) (net.IP, string) {
	host, zone, scoped := strings.Cut(s, "%")
	ip := net.ParseIP(host)
	if ip == nil {
		return nil, ""
	}
	need := ip.To4() == nil && ip.IsLinkLocalUnicast()
	if scoped != need || scoped && (zone == "" || len(zone) > 128 || strings.ContainsAny(zone, "%[]/")) {
		return nil, ""
	}
	return ip, zone
}
func onLAN(host string) bool {
	ip, zone := literal(host)
	if zone == "" {
		return local(ip)
	}
	for _, l := range ipv6Links() {
		if zone != l.iface.Name && zone != strconv.Itoa(l.iface.Index) {
			continue
		}
		for _, n := range l.nets {
			if n.Contains(ip) {
				return true
			}
		}
	}
	return false
}

# HevSocks5Server

[![status](https://github.com/heiher/hev-socks5-server/actions/workflows/ci.yml/badge.svg?branch=main&event=push)](https://github.com/heiher/hev-socks5-server)

HevSocks5Server is a simple, lightweight SOCKS4/SOCKS4a/SOCKS5 server.

For more infos, see https://github.com/heiher/hev-socks5-server

## Debian Repository

## Currently supported debian/ubuntu versions:
 * buster
 * bullseye
 * bookworm
 * trixie
 * noble
 * jammy
 * focal

## How to add this repository:

### Automatically via script
```
wget -O- https://smeinecke.github.io/hev-socks5-server/add-repository.sh | bash
```

### Manually
```
apt-get install wget ca-certificates gpg
wget -O- https://smeinecke.github.io/hev-socks5-server/public.key | gpg --dearmor -o /usr/share/keyrings/smeinecke.github.io-hev-socks5-server.gpg
source /etc/os-release
echo "deb [signed-by=/usr/share/keyrings/smeinecke.github.io-hev-socks5-server.gpg] https://smeinecke.github.io/hev-socks5-server/repo ${VERSION_CODENAME} main" > /etc/apt/sources.list.d/hev-socks5-server.list
```

### Windows (MSVC + Clang)

The same `Makefile` builds natively with clang targeting MSVC. Open a Visual
Studio developer prompt (clang from the VS LLVM component or `PATH`), make
sure GNU make and a POSIX `sh.exe` (for example the one of Git for Windows,
`C:\Program Files\Git\usr\bin`) are on `PATH`, then:

```bat
git clone --recursive https://github.com/heiher/hev-socks5-server
cd hev-socks5-server
make
make ARCH=x86
make ARCH=arm64
make shared
```

`ARCH` is `x64` (default), `x86` or `arm64` and must match the developer
prompt architecture. The executable is `bin/hev-socks5-server.exe`; the shared
library is `bin/hev-socks5-server.dll` with the import library
`bin/hev-socks5-server.dll.lib`, it embeds the third-parts. Run `make clean`
when switching between the executable and the shared library.

On native Windows there is no daemon mode (`pid-file` only writes the process
id), no `limit-nofile`, and no `bind-interface`/`mark`. `SIGUSR1` is replaced
by a named event, see
[Live updating authentication file](#live-updating-authentication-file).
Stop the server with Ctrl+C.

## How to Use

### Config

```yaml
main:
  # Worker threads
  workers: 4
  # Listen port
  port: 1080
  # Listen address (ipv4|ipv6)
  # Can be a single address or a YAML list for multiple addresses.
  # Maximum number of listen addresses: HEV_CONFIG_MAX_LISTEN_ADDRESSES (16)
  listen-address:
    - '::'
    - '127.0.0.1'
  # UDP listen port (0: random, a-b: range)
  # A port serves one UDP ASSOCIATE with DST port 0 per client IP at a time,
  # so a fixed port allows one and a range of N ports allows N. Others are
  # rejected. On Windows a port serves one UDP ASSOCIATE at a time, whatever
  # the client IP and DST port.
# udp-port: 0
  # UDP listen address (ipv4|ipv6)
# udp-listen-address: '::1'
  # UDP public address (ipv4)
# udp-public-address-v4: ''
  # UDP public address (ipv6)
# udp-public-address-v6: ''
  # Listen ipv6 only
  listen-ipv6-only: false
  # Bind source address (ipv4|ipv6)
  # It is overridden by bind-address-v{4,6} if specified
  bind-address: ''
  # Bind source address (ipv4)
  bind-address-v4: ''
  # Bind source address (ipv6)
  bind-address-v6: ''
  # Bind source network interface
  bind-interface: ''
  # Domain address type (ipv4|ipv6|unspec)
  domain-address-type: unspec
  # Socket mark (hex: 0x1, dec: 1, oct: 01)
  mark: 0
  # TCP fastopen
# tcp-fastopen: false

#auth:
# file: conf/auth.txt
# username:
# password:

#misc:
  # task stack size (bytes)
# task-stack-size: 38192
  # udp socket recv buffer (SO_RCVBUF) size (bytes)
# udp-recv-buffer-size: 524288
  # number of udp buffers in splice, 1500 bytes per buffer.
# udp-copy-buffer-nums: 10
  # TCP connect timeout (ms)
# connect-timeout: 10000
  # TCP read-write timeout (ms)
# tcp-read-write-timeout: 300000
  # UDP timeout before a session is established (ms)
# udp-new-timeout: 10000
  # UDP read-write timeout (ms)
# udp-read-write-timeout: 60000
  # null, stdout, stderr or file-path
# log-file: null
  # debug, info, warn or error
# log-level: warn
  # If present, run as a daemon with this pid file
# pid-file: /run/hev-socks5-server.pid
  # If present, set rlimit nofile; else use default value
# limit-nofile: 65535
```

`listen-address` supports up to `HEV_CONFIG_MAX_LISTEN_ADDRESSES` entries
(currently 16). If only one address is needed,
you can still use the scalar form: `listen-address: '::'`.

### Configuration overrides with conf.d

You can place additional YAML files in a `conf.d` directory next to the main
configuration file. These files are loaded in sorted order and override the
main config. For `/etc/hev-socks5-server.yml` the directory is
`/etc/hev-socks5-server.d/`.

```bash
/etc/hev-socks5-server.d/
  00-port.yml
  01-bind.yml
```

Files must end with `.yml` or `.yaml`. Sorting is lexicographic, so use
zero-padded prefixes like `00-`, `01-`, `02-` to control the order.

Each conf.d file uses the same YAML format as the main config. Later files
replace earlier values. Optional address, path, interface, and authentication
settings can be disabled by setting them to an empty value or `null` (for
example `log-file: null`); required settings (`workers`, `port`,
`listen-address`) cannot be removed through conf.d. The family-specific
`bind-address-v4` and `bind-address-v6` keys override `bind-address` for
their address family, including when they are set in different files.
Numeric and enumerated settings should be reset by writing the desired value
explicitly.

### Authentication file

```
<USERNAME> <SPACE> <PASSWORD> [<SPACE> <MARK>] <LF>
```

- USERNAME: A string of up to 255 characters
- PASSWORD: A string of up to 255 characters
- MARK: Optional hexadecimal socket mark

SOCKS4 and SOCKS4a have no standard username/password authentication mechanism.
When authentication is configured, SOCKS4/SOCKS4a connections are rejected and
SOCKS5 authentication is required.

### Run

```bash
bin/hev-socks5-server conf/main.yml
```

### Live updating authentication file

Send signal `SIGUSR1` to socks5 server process after the authentication file is updated.

```bash
killall -SIGUSR1 hev-socks5-server
```

On Windows, signal the named event `Local\hev-socks5-server-reload-<pid>`
instead, for example from PowerShell:

```powershell
$pid_ = (Get-Process hev-socks5-server).Id
[Threading.EventWaitHandle]::OpenExisting("Local\hev-socks5-server-reload-$pid_").Set()
```

### Limit number of connections

For example, limit the number of connections for `jerry` up to `2`:

#### Config

```yaml
auth:
  file: conf/auth.txt
```

#### Auth file

```
jerry pass 1a
```

#### IPtables

```bash
iptables -A OUTPUT -p tcp --syn -m mark --mark 0x1a -m connlimit --connlimit-above 2 -j REJECT
```

#### OpenWrt 23.05+

Repo: https://github.com/openwrt/packages/tree/master/net/hev-socks5-server

```sh
# Install package
opkg install hev-socks5-server

# Edit /etc/config/hev-socks5-server

# Restart service
/etc/init.d/hev-socks5-server restart
```

## API

### C

```c
/**
 * hev_socks5_server_main_from_file:
 * @config_path: config file path
 *
 * Start and run the socks5 server, this function will blocks until the
 * hev_socks5_server_quit is called or an error occurs.
 *
 * Returns: returns zero on successful, otherwise returns -1.
 *
 * Since: 2.6.7
 */
int hev_socks5_server_main_from_file (const char *config_path);

/**
 * hev_socks5_server_main_from_file_with_confd:
 * @config_path: config file path
 * @confd_path: optional conf.d directory path
 *
 * Start and run the socks5 server, this function will blocks until the
 * hev_socks5_server_quit is called or an error occurs. If @confd_path is
 * provided and exists, YAML files in that directory are loaded in sorted
 * order and override the main configuration.
 *
 * Returns: returns zero on successful, otherwise returns -1.
 */
int hev_socks5_server_main_from_file_with_confd (const char *config_path,
                                                 const char *confd_path);

/**
 * hev_socks5_server_main_from_str:
 * @config_str: string config
 * @config_len: the byte length of string config
 *
 * Start and run the socks5 server, this function will blocks until the
 * hev_socks5_server_quit is called or an error occurs.
 *
 * Returns: returns zero on successful, otherwise returns -1.
 *
 * Since: 2.6.7
 */
int hev_socks5_server_main_from_str (const unsigned char *config_str,
                                     unsigned int config_len);

/**
 * hev_socks5_server_quit:
 *
 * Stop the socks5 server.
 *
 * Since: 2.6.7
 */
void hev_socks5_server_quit (void);
```

### Java

```java
public class Socks5Service {
	private static native boolean Socks5StartService(String config_path);
	private static native boolean Socks5StopService();
	private static native boolean Socks5IsRunning();

	static {
		System.loadLibrary("hev-socks5-server");
	}
```

### Kotlin

```kt
object Socks5Service {
    private external fun Socks5StartService(config_path: String): Boolean
    private external fun Socks5StopService(): Boolean
    private external fun Socks5IsRunning(): Boolean

    init {
        System.loadLibrary("hev-socks5-server")
    }
}
```

Allow overriding the package and class names in `Application.mk`[^3].

```makefile
APP_CFLAGS := -DPKGNAME=hev/socks5 -DCLSNAME=Socks5Service
```

## Use Cases

### Android App

* [Socks5](https://github.com/heiher/socks5)

### iOS App

* [Socks5](https://github.com/heiher/socks5-ios)

## Contributors

* **ammar faizi** - https://github.com/ammarfaizi2
* **hev** - https://hev.cc
* **pexcn** - <i@pexcn.me>

## License

MIT

[^1]: Windows is not supported at this time.
[^2]: See [protocol specification](https://github.com/heiher/hev-socks5-core/tree/main?tab=readme-ov-file#udp-in-tcp). The [hev-socks5-tunnel](https://github.com/heiher/hev-socks5-tunnel) and [hev-socks5-tproxy](https://github.com/heiher/hev-socks5-tproxy) clients support UDP relay over TCP.
[^3]: See [Application.mk](https://github.com/heiher/socks5/blob/364084079be989233286af2e33048a442fd06f45/app/src/main/jni/Application.mk#L19)

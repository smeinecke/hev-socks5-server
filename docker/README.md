# hev-socks5-server for docker

## Usage

Available environment variables:
```bash
PORT            # decimal TCP port
LISTEN_ADDRESS  # single IPv4 or IPv6 listen address
AUTH            # username:password
```

In `AUTH`, the first colon separates the username from the password. The
password may contain additional colons, spaces, quotes, and shell-significant
characters; the entrypoint writes it as a properly quoted YAML `conf.d`
override instead of editing the shipped configuration with `sed`.

Prebuilt images are published to GitHub Packages:

* `ghcr.io/heiher/hev-socks5-server:latest`: the latest published version
* `ghcr.io/heiher/hev-socks5-server:nightly`: the latest source build of `main`
* `ghcr.io/heiher/hev-socks5-server:X.Y.Z`: the specific version

```bash
docker run -d \
  --name hev-socks5-server \
  --restart always \
  --net host \
  -e PORT=1081 \
  -e AUTH="user:pass" \
  ghcr.io/heiher/hev-socks5-server:latest
```

Build image from source:

```bash
cd hev-socks5-server
docker build -t hev-socks5-server -f docker/Dockerfile .
docker run -d \
  --name hev-socks5-server \
  --restart always \
  --net host \
  -e PORT=1081 \
  -e AUTH="user:pass" \
  hev-socks5-server
```

#!/bin/sh
set -eu

IMAGE=${IMAGE:-hev-debian-systemd-test:local}
CONTAINER=${CONTAINER:-hev-debian-systemd-test-$$}
OUT_DIR=debian/artifacts

cleanup()
{
    docker rm -f "$CONTAINER" >/dev/null 2>&1 || true
}
trap cleanup EXIT

require_command()
{
    if ! command -v "$1" >/dev/null 2>&1; then
        echo "missing required command: $1" >&2
        exit 1
    fi
}

require_command docker
require_command dpkg-buildpackage
require_command dpkg-architecture
require_command dpkg-parsechangelog

if ! docker info >/dev/null 2>&1; then
    echo "Docker daemon is not available" >&2
    exit 1
fi

mkdir -p "$OUT_DIR"

VERSION=$(dpkg-parsechangelog -l debian/changelog -S Version)
ARCH=$(dpkg-architecture -qDEB_HOST_ARCH)
DEB_NAME="hev-socks5-server_${VERSION}_${ARCH}.deb"
DEB="../$DEB_NAME"

echo "==> Building Debian package"
dpkg-buildpackage -us -uc -b

if [ ! -f "$DEB" ]; then
    echo "expected package was not produced: $DEB" >&2
    exit 1
fi

cp "$DEB" "$OUT_DIR/$DEB_NAME"
echo "==> Package artifact: $OUT_DIR/$DEB_NAME"

echo "==> Building systemd test image"
docker build -f tests/integration/debian-systemd.Dockerfile \
    --build-arg "DEB_FILE=$DEB_NAME" \
    -t "$IMAGE" .

cleanup
echo "==> Starting systemd container"
docker run -d \
    --name "$CONTAINER" \
    --privileged \
    --cgroupns=host \
    --tmpfs /tmp \
    --tmpfs /run \
    --tmpfs /run/lock \
    "$IMAGE" >/dev/null

echo "==> Waiting for systemd"
i=0
ready=0
while [ "$i" -lt 100 ]; do
    running=$(docker inspect -f '{{.State.Running}}' "$CONTAINER" \
        2>/dev/null || echo false)
    if [ "$running" != "true" ]; then
        echo "systemd container exited" >&2
        docker logs "$CONTAINER" 1>&2 || true
        exit 1
    fi

    state=$(docker exec "$CONTAINER" systemctl is-system-running \
        2>/dev/null | sed -n '1p' || true)
    case $state in
        running|degraded)
            ready=1
            break
            ;;
    esac

    i=$((i + 1))
    sleep 0.1
done

if [ "$ready" -ne 1 ]; then
    echo "timed out waiting for systemd" >&2
    docker logs "$CONTAINER" 1>&2 || true
    exit 1
fi

echo "==> Running package and service probes"
if docker exec "$CONTAINER" \
    python3 /opt/hev-smoke/debian_systemd_probe.py; then
    echo "Debian package/systemd integration test passed"
else
    status=$?
    echo "Debian package/systemd integration test failed" >&2
    docker logs --tail 200 "$CONTAINER" 1>&2 || true
    exit "$status"
fi

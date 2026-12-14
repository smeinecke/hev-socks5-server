#!/bin/sh

set -eu

CONF_DIR=/tmp/hev-socks5-server.d
OVERRIDE=$CONF_DIR/99-docker.yml

die()
{
    echo "entrypoint: $*" >&2
    exit 1
}

yaml_sq()
{
    printf '%s' "$1" | sed "s/'/''/g"
}

mkdir -p "$CONF_DIR"
rm -f "$OVERRIDE"

if [ -n "${PORT:-}" ]; then
    case $PORT in
        *[!0-9]*)
            die "PORT must contain only digits"
            ;;
    esac
fi

if [ -n "${PORT:-}" ] || [ -n "${LISTEN_ADDRESS:-}" ]; then
    {
        echo "main:"
        if [ -n "${PORT:-}" ]; then
            echo "  port: $PORT"
        fi
        if [ -n "${LISTEN_ADDRESS:-}" ]; then
            printf "  listen-address: '%s'\n" \
                "$(yaml_sq "$LISTEN_ADDRESS")"
        fi
    } >>"$OVERRIDE"
fi

if [ -n "${AUTH:-}" ]; then
    case $AUTH in
        *:*) ;;
        *)
            die "AUTH must use the form username:password"
            ;;
    esac

    AUTH_USER=${AUTH%%:*}
    AUTH_PASSWORD=${AUTH#*:}
    if [ -z "$AUTH_USER" ] || [ -z "$AUTH_PASSWORD" ]; then
        die "AUTH username and password must not be empty"
    fi

    {
        echo "auth:"
        printf "  username: '%s'\n" "$(yaml_sq "$AUTH_USER")"
        printf "  password: '%s'\n" "$(yaml_sq "$AUTH_PASSWORD")"
    } >>"$OVERRIDE"
fi

exec /app/bin/hev-socks5-server /app/etc/hev-socks5-server.yml "$CONF_DIR"

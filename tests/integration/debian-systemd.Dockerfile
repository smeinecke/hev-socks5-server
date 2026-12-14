FROM debian:trixie

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        dbus \
        python3 \
        systemd \
        systemd-sysv \
    && rm -rf /var/lib/apt/lists/*

# Package maintainer scripts must not try to start services while the image
# itself is being built.  systemd is started later as container PID 1.
RUN printf '#!/bin/sh\nexit 101\n' >/usr/sbin/policy-rc.d \
    && chmod +x /usr/sbin/policy-rc.d

ARG DEB_FILE
COPY debian/artifacts/${DEB_FILE} /tmp/debs/
RUN dpkg -i /tmp/debs/*.deb \
    || { apt-get update && apt-get install -y -f && dpkg -i /tmp/debs/*.deb; } \
    && rm -f /tmp/debs/*.deb /usr/sbin/policy-rc.d

COPY tests/smoke.py /opt/hev-smoke/smoke.py
COPY tests/hevtest /opt/hev-smoke/hevtest
COPY tests/integration/debian_systemd_probe.py /opt/hev-smoke/debian_systemd_probe.py

STOPSIGNAL SIGRTMIN+3
CMD ["/lib/systemd/systemd"]

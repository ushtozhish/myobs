# A rented server as the hoster hands it over, for the bondctl test (bond.yml): Ubuntu 24.04 with systemd and
# sshd, root signs in with a password; plus «op», a user with sudo that asks for the password.
ARG BASE=ubuntu:24.04
FROM ${BASE}
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update -q && apt-get install -y -q --no-install-recommends systemd systemd-sysv openssh-server sudo ufw iptables \
 && rm -rf /var/lib/apt/lists/* \
 && echo 'root:rootpass-123' | chpasswd \
 && useradd -m -s /bin/bash -G sudo op && echo 'op:oppass-123' | chpasswd \
 && printf 'PermitRootLogin yes\nPasswordAuthentication yes\n' > /etc/ssh/sshd_config.d/10-test.conf \
 && systemctl enable ssh \
 && rm -f /etc/ssh/ssh_host_*_key* && ssh-keygen -A
STOPSIGNAL SIGRTMIN+3
CMD ["/sbin/init"]

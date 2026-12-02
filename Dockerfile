FROM devkitpro/devkitarm:latest

ENV DEBIAN_FRONTEND=noninteractive
ENV DEVKITPRO=/opt/devkitpro
ENV PATH="/opt/devkitpro/tools/bin:/opt/devkitpro/devkitARM/bin:${PATH}"

RUN apt-get update && apt-get install -y --no-install-recommends \
    python3 \
    python3-pil \
    ca-certificates \
    curl \
    unzip \
    && rm -rf /var/lib/apt/lists/*

# Optional CIA packaging tools (bannertool + makerom) for Linux x86_64
RUN set -e; \
    ARCH="$(uname -m)"; \
    if [ "$ARCH" = "x86_64" ]; then \
      curl -fsSL -o /tmp/makerom.zip "https://github.com/3DSGuy/Project_CTR/releases/download/makerom-v0.18.4/makerom-v0.18.4-ubuntu_x86_64.zip" \
      && unzip -o /tmp/makerom.zip -d /tmp/makerom \
      && install -m 0755 /tmp/makerom/makerom /opt/devkitpro/tools/bin/makerom \
      && rm -rf /tmp/makerom /tmp/makerom.zip \
      && curl -fsSL -o /tmp/bannertool.zip "https://github.com/Steveice10/bannertool/releases/download/1.2.0/bannertool.zip" \
      && unzip -o /tmp/bannertool.zip -d /tmp/bannertool \
      && install -m 0755 /tmp/bannertool/linux-x86_64/bannertool /opt/devkitpro/tools/bin/bannertool \
      && rm -rf /tmp/bannertool /tmp/bannertool.zip || true; \
    fi

WORKDIR /work
ENTRYPOINT ["python3", "build.py"]

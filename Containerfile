ARG UBUNTU_BASE_IMAGE=ubuntu:22.04
FROM ${UBUNTU_BASE_IMAGE}
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    git ca-certificates wget python3 python3-pip python3-dev \
    python3-setuptools python3-wheel cmake ninja-build gperf ccache \
    device-tree-compiler xz-utils file make gcc g++ \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /workdir
CMD ["./build.sh"]

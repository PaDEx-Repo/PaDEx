
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive
ENV LANG=C.UTF-8

RUN apt-get update && apt-get install -y --no-install-recommends \
	bc \
	bison \
	build-essential \
	ca-certificates \
	ccache \
	cpio \
	curl \
	device-tree-compiler \
	file \
	flex \
	git \
	libgnutls28-dev \
	libncurses-dev \
	libssl-dev \
	libtool \
	mtools \
	pkg-config \
	python3 \
	python3-pip \
	python3-pyelftools \
	repo \
	rsync \
	sudo \
	unzip \
	uuid-dev \
	wget \
	xz-utils \
	&& rm -rf /var/lib/apt/lists/*


WORKDIR /padex
CMD ["/bin/bash"]

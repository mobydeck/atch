# Cross-compiles for FreeBSD: clang can target it, but needs the headers and
# libraries of the system itself. The binaries run on this version and later.
FROM alpine:latest

RUN apk add --no-cache clang lld make curl xz

# When changing the version, take the checksums from the MANIFEST files next to
# base.txz. Versions that are no longer supported move to the archive server.
ENV FREEBSD=14.5
ARG SHA256_amd64=d16b68fe0e9e136ce67ab1084042c848bbffecd1eb295f206bd1c6785deb45a4
ARG SHA256_arm64=4b7a61ed4ddbd598b5048d5800898ba0d43dcba4cdb12ba58302e0202eaa26aa

RUN set -e; \
	fetch() { \
		file=$2/$FREEBSD-RELEASE/base.txz; \
		curl -fsSL --connect-timeout 20 -o /tmp/base.txz \
			"https://download.freebsd.org/releases/$file" || \
		curl -fsSL --connect-timeout 20 -o /tmp/base.txz \
			"http://ftp-archive.freebsd.org/pub/FreeBSD-Archive/old-releases/$file"; \
		echo "$3  /tmp/base.txz" | sha256sum -c; \
		mkdir -p "/freebsd/$1"; \
		tar -xJf /tmp/base.txz -C "/freebsd/$1" ./usr/include ./usr/lib ./lib; \
		rm /tmp/base.txz; \
	}; \
	fetch amd64 amd64 "$SHA256_amd64"; \
	fetch arm64 arm64/aarch64 "$SHA256_arm64"

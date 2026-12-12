# Keep the source image and package archive fixed for an auditable RC build.
# Update these together in a reviewed commit when refreshing Debian security
# patches; do not silently consume whichever packages are newest on build day.
ARG DEBIAN_BASE=debian:bookworm-slim@sha256:734a72b3d6142a71993b4bc580ca01d8ca687f77a2c422d96a961d3376b179bc
ARG DEBIAN_SNAPSHOT=20261212T000000Z
ARG SOURCE_DATE_EPOCH=0

FROM ${DEBIAN_BASE} AS build

ENV DEBIAN_FRONTEND=noninteractive
ARG DEBIAN_SNAPSHOT
ARG SOURCE_DATE_EPOCH
ENV SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH}
RUN rm -f /etc/apt/sources.list.d/debian.sources \
 && printf '%s\n' \
    "deb [check-valid-until=no] http://snapshot.debian.org/archive/debian/${DEBIAN_SNAPSHOT}/ bookworm main" \
    "deb [check-valid-until=no] http://snapshot.debian.org/archive/debian/${DEBIAN_SNAPSHOT}/ bookworm-updates main" \
    "deb [check-valid-until=no] http://snapshot.debian.org/archive/debian-security/${DEBIAN_SNAPSHOT}/ bookworm-security main" \
    > /etc/apt/sources.list \
 && apt-get update -o Acquire::Check-Valid-Until=false \
 && apt-get upgrade -y --no-install-recommends \
 && apt-get install -y --no-install-recommends \
    autoconf automake gcc g++ make libtool pkg-config \
    libjansson-dev libpq-dev libssl-dev libreadline-dev libargon2-dev \
    libbsd-dev uuid-dev \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .
RUN autoreconf -fi \
 && ./configure --enable-postgres --enable-production \
 && make -j2 SANITIZE_FLAGS=

FROM ${DEBIAN_BASE} AS runtime
ENV DEBIAN_FRONTEND=noninteractive
ARG DEBIAN_SNAPSHOT
ARG SOURCE_DATE_EPOCH
# The runtime image is intentionally non-root and /app is read-only. Keep the
# default server log in a writable, ephemeral location unless deployment config
# explicitly selects a persistent log path.
ENV TWCLONE_LOG_PATH=/tmp/twclone.log
RUN rm -f /etc/apt/sources.list.d/debian.sources \
 && printf '%s\n' \
    "deb [check-valid-until=no] http://snapshot.debian.org/archive/debian/${DEBIAN_SNAPSHOT}/ bookworm main" \
    "deb [check-valid-until=no] http://snapshot.debian.org/archive/debian/${DEBIAN_SNAPSHOT}/ bookworm-updates main" \
    "deb [check-valid-until=no] http://snapshot.debian.org/archive/debian-security/${DEBIAN_SNAPSHOT}/ bookworm-security main" \
    > /etc/apt/sources.list \
 && apt-get update -o Acquire::Check-Valid-Until=false \
 && apt-get upgrade -y --no-install-recommends \
 && apt-get install -y --no-install-recommends \
    libjansson4 libpq5 libssl3 libreadline8 libargon2-1 libbsd0 \
    postgresql-client python3 python3-psycopg python3-jwt python3-cryptography \
 && rm -rf /var/lib/apt/lists/* /var/log/apt \
 && rm -f /var/log/dpkg.log /var/log/alternatives.log /var/cache/ldconfig/aux-cache \
 && groupadd --system --gid 10001 twclone \
 && useradd --system --uid 10001 --gid 10001 --home-dir /nonexistent \
      --shell /usr/sbin/nologin twclone

WORKDIR /app/bin
COPY --from=build /src/bin/server /app/bin/server
COPY --from=build /src/bin/bigbang /app/bin/bigbang
COPY tools/feedback_github_publisher.py /app/bin/feedback_github_publisher.py
COPY tools/argon2id_passwords.py /app/bin/argon2id_passwords.py
COPY tools/lock_seed_sysop_password.py /app/bin/lock_seed_sysop_password.py
COPY --from=build /src/sql/pg /app/sql/pg
COPY docker/bigbang.beta.json /app/bin/bigbang.json
COPY docker/entrypoint-server.sh /app/entrypoint-server.sh
COPY docker/entrypoint-migrate.sh /app/entrypoint-migrate.sh
COPY docker/grant-runtime-privileges.sql /app/grant-runtime-privileges.sql
RUN chmod 0555 /app/entrypoint-server.sh /app/entrypoint-migrate.sh \
 && chmod -R a-w /app

USER 10001:10001
ENTRYPOINT ["/app/entrypoint-server.sh"]

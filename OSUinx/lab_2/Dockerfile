FROM debian:stable-slim

COPY worker.sh /usr/local/bin/worker.sh
RUN chmod 0755 /usr/local/bin/worker.sh && mkdir -p /data

ENV SHARED_DIR=/data
VOLUME /data

ENTRYPOINT ["/usr/local/bin/worker.sh"]

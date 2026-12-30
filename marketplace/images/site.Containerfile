# The handbook and the lab. The context is the directory that
# marketplace/labs/build.sh makes.
FROM docker.io/nginxinc/nginx-unprivileged:1.29-alpine@sha256:0c79d56aee561a1d81c63f00eee5fb5fe29279560cdc55e91425133104c7fbe6 AS site
USER root
COPY . /site
# Compressed once, here, and not at every request.
RUN find /site -type f ! -name '*.zip' -exec gzip -9 -k {} + && chmod -R a+rX /site

FROM docker.io/nginxinc/nginx-unprivileged:1.29-alpine@sha256:0c79d56aee561a1d81c63f00eee5fb5fe29279560cdc55e91425133104c7fbe6
COPY --from=site /site /usr/share/nginx/html
COPY --from=site /site/nginx.conf /etc/nginx/nginx.conf

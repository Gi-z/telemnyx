#!/usr/bin/env bash
# Runs a local Grafana with the telemnyx dashboard: http://localhost:3000 (no login needed to view;
# admin/admin to edit). Needs Grafana (brew install grafana). Installs the Infinity plugin on the
# first run. Everything Grafana writes goes to tools/grafana/.data/, which is git-ignored.
set -euo pipefail

INFINITY_VERSION=4.1.9
HERE="$(cd "$(dirname "$0")" && pwd)"
GRAFANA_HOME="${GRAFANA_HOME:-$(brew --prefix)/opt/grafana/share/grafana}"
GRAFANA_BIN="${GRAFANA_BIN:-$(brew --prefix)/opt/grafana/bin/grafana}"
DATA="$HERE/.data"

if [ ! -d "$DATA/plugins/yesoreyeram-infinity-datasource" ]; then
    "$GRAFANA_BIN" cli --homepath "$GRAFANA_HOME" --pluginsDir "$DATA/plugins" \
        plugins install yesoreyeram-infinity-datasource "$INFINITY_VERSION"
fi

export TELEMNYX_GRAFANA="$HERE"
exec "$GRAFANA_BIN" server --homepath "$GRAFANA_HOME" \
    cfg:default.paths.data="$DATA" \
    cfg:default.paths.logs="$DATA/logs" \
    cfg:default.paths.plugins="$DATA/plugins" \
    cfg:default.paths.provisioning="$HERE/provisioning" \
    cfg:server.http_addr=127.0.0.1 \
    cfg:auth.anonymous.enabled=true \
    cfg:auth.anonymous.org_role=Viewer \
    cfg:dashboards.default_home_dashboard_path="$HERE/dashboards/telemnyx.json" \
    cfg:analytics.reporting_enabled=false \
    cfg:analytics.check_for_updates=false \
    cfg:analytics.check_for_plugin_updates=false \
    cfg:news.news_feed_enabled=false

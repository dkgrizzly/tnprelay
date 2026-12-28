#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PANOD="$ROOT/build/panod"
PANOTEST="$ROOT/build/panotest"
PANOSIM="$ROOT/build/panosim"

TMP="$(mktemp -d /tmp/pano_itest.XXXXXX)"
PIDS=()

cleanup() {
    for p in "${PIDS[@]:-}"; do
        if [[ -n "$p" ]] && kill -0 "$p" 2>/dev/null; then
            kill "$p" 2>/dev/null || true
            wait "$p" 2>/dev/null || true
        fi
    done
    rm -rf "$TMP"
}
trap cleanup EXIT

wait_for() {
    local desc="$1"
    local tries="$2"
    shift 2
    for ((i = 0; i < tries; i++)); do
        if "$@"; then
            return 0
        fi
        sleep 0.1
    done
    echo "FAIL: timed out waiting for: $desc" >&2
    return 1
}

stat_val() {
    local file="$1" key="$2"
    awk -F= -v k="$key" '$1 == k { print $2 }' "$file" 2>/dev/null || echo "0"
}

cat > "$TMP/discovery.conf" <<EOF
[discovery]
devices = $TMP/devices.conf
interfaces = lo
targets = 127.0.0.1
discover_src_port = 18320
tnp_port = 18321
poll_interval_ms = 200
probe_timeout_ms = 250
offline_timeout_ms = 5000
backoff_initial_ms = 200
backoff_max_ms = 1000
healthy_uptime_ms = 2000
stop_grace_ms = 1000
watch_devices = true
log_level = debug
EOF

# Helper relay wrapper for reload/PID tracking tests
cat > "$TMP/hold_relay.sh" <<'EOF'
#!/usr/bin/env bash
TAG="$1"
PIDFILE="$2"
echo "$$:$TAG" > "$PIDFILE"
trap 'exit 0' TERM INT
while true; do
    sleep 0.2
done
EOF
chmod +x "$TMP/hold_relay.sh"

echo "=== Scenario A: Discovery + Dispatch + panotest (EDID, LED, pattern, VDC 1.5) ==="
STATS_A="$TMP/stats_a"
"$PANOSIM" --bind 127.0.0.1 --port 18321 --mac 00:1c:02:11:22:33 --stats-file "$STATS_A" >"$TMP/sim_a.log" 2>&1 &
SIM_A=$!
PIDS+=("$SIM_A")

cat > "$TMP/devices.conf" <<EOF
[default]
enabled = true
autoconnect = true
command = $PANOTEST --ip %i --port 18321 --mac %m --mode all --led-demo --hold 0
EOF

"$PANOD" -f -c "$TMP/discovery.conf" >"$TMP/panod_a.log" 2>&1 &
PD_A=$!
PIDS+=("$PD_A")

wait_for "panosim records EDID, LED, pattern, VDC 1.5" 80 bash -c "
    [[ \$(awk -F= '\$1==\"edid_reads\"{print \$2}' '$STATS_A') -ge 32 ]] &&
    [[ \$(awk -F= '\$1==\"led_writes\"{print \$2}' '$STATS_A') -ge 12 ]] &&
    [[ \$(awk -F= '\$1==\"pattern_writes\"{print \$2}' '$STATS_A') -ge 2 ]] &&
    [[ \$(awk -F= '\$1==\"vdc_cmds\"{print \$2}' '$STATS_A') -ge 8 ]]
"
kill "$PD_A" && wait "$PD_A" || true
kill "$SIM_A" && wait "$SIM_A" || true
echo "PASS: Scenario A"

echo "=== Scenario B: Hot-reload (SIGHUP) keeps unchanged PID, restarts changed, stops disabled, rejects invalid ==="
"$PANOSIM" --bind 127.0.0.1 --port 18321 --mac 00:1c:02:11:22:33 --stats-file "$TMP/stats_b" >"$TMP/sim_b.log" 2>&1 &
SIM_B=$!
PIDS+=("$SIM_B")

PIDFILE="$TMP/relay.pid"
rm -f "$PIDFILE"
cat > "$TMP/devices.conf" <<EOF
[00:1c:02:11:22:33]
enabled = true
autoconnect = true
command = $TMP/hold_relay.sh v1 $PIDFILE
EOF

"$PANOD" -f -c "$TMP/discovery.conf" >"$TMP/panod_b.log" 2>&1 &
PD_B=$!
PIDS+=("$PD_B")

wait_for "relay v1 started" 50 grep -q ':v1$' "$PIDFILE"
PID_V1="$(cut -d: -f1 "$PIDFILE")"

# Invalid reload must keep v1 alive
printf '[bad-mac]\ncommand = /bin/true\n' > "$TMP/devices.conf"
kill -HUP "$PD_B"
sleep 0.3
kill -0 "$PID_V1"

# Unchanged section (even with comment edit) must keep exact same PID
cat > "$TMP/devices.conf" <<EOF
# harmless comment
[00:1c:02:11:22:33]
enabled = true
autoconnect = true
command = $TMP/hold_relay.sh v1 $PIDFILE
EOF
kill -HUP "$PD_B"
sleep 0.3
PID_V1_AFTER="$(cut -d: -f1 "$PIDFILE")"
[[ "$PID_V1" == "$PID_V1_AFTER" ]]
kill -0 "$PID_V1"

# Changed command must restart with new PID
cat > "$TMP/devices.conf" <<EOF
[00:1c:02:11:22:33]
enabled = true
autoconnect = true
command = $TMP/hold_relay.sh v2 $PIDFILE
EOF
kill -HUP "$PD_B"
wait_for "relay v2 started" 50 grep -q ':v2$' "$PIDFILE"
PID_V2="$(cut -d: -f1 "$PIDFILE")"
[[ "$PID_V2" != "$PID_V1" ]]

# Disabling must stop v2
cat > "$TMP/devices.conf" <<EOF
[00:1c:02:11:22:33]
enabled = false
EOF
kill -HUP "$PD_B"
wait_for "relay v2 stopped" 50 bash -c "! kill -0 '$PID_V2' 2>/dev/null"

kill "$PD_B" && wait "$PD_B" || true
kill "$SIM_B" && wait "$SIM_B" || true
echo "PASS: Scenario B"

echo "=== Scenario C: autoconnect=false (DGRAM 0x00ff button trigger) ==="
"$PANOSIM" --bind 127.0.0.1 --port 18321 --mac 00:1c:02:22:33:44 --stats-file "$TMP/stats_c" >"$TMP/sim_c.log" 2>&1 &
SIM_C=$!
PIDS+=("$SIM_C")

PIDFILE_C="$TMP/relay_c.pid"
rm -f "$PIDFILE_C"
cat > "$TMP/devices.conf" <<EOF
[00:1c:02:22:33:44]
enabled = true
autoconnect = false
command = $TMP/hold_relay.sh btn_dgram $PIDFILE_C
EOF

"$PANOD" -f -c "$TMP/discovery.conf" >"$TMP/panod_c.log" 2>&1 &
PD_C=$!
PIDS+=("$PD_C")

wait_for "panod discovers unit C" 50 grep -q '00:1c:02:22:33:44' "$TMP/panod_c.log"
sleep 0.6
if [[ -f "$PIDFILE_C" ]]; then
    echo "FAIL: relay launched before button press in Scenario C" >&2
    exit 1
fi
kill -USR1 "$SIM_C"
wait_for "relay launched after DGRAM button press" 50 grep -q ':btn_dgram$' "$PIDFILE_C"
PID_C="$(cut -d: -f1 "$PIDFILE_C")"

kill "$PD_C" && wait "$PD_C" || true
kill "$SIM_C" && wait "$SIM_C" || true
echo "PASS: Scenario C"

echo "=== Scenario D: autoconnect=false (idle-session IRQ fallback, --no-dgram-mem) ==="
STATS_D="$TMP/stats_d"
"$PANOSIM" --bind 127.0.0.1 --port 18321 --mac 00:1c:02:33:44:55 --no-dgram-mem --stats-file "$STATS_D" >"$TMP/sim_d.log" 2>&1 &
SIM_D=$!
PIDS+=("$SIM_D")

PIDFILE_D="$TMP/relay_d.pid"
rm -f "$PIDFILE_D"
cat > "$TMP/devices.conf" <<EOF
[00:1c:02:33:44:55]
enabled = true
autoconnect = false
command = $TMP/hold_relay.sh btn_irq $PIDFILE_D
EOF

"$PANOD" -f -c "$TMP/discovery.conf" >"$TMP/panod_d.log" 2>&1 &
PD_D=$!
PIDS+=("$PD_D")

wait_for "idle TNP session active" 80 grep -q 'idle TNP session active' "$TMP/panod_d.log"
sleep 0.3
if [[ -f "$PIDFILE_D" ]]; then
    echo "FAIL: relay launched before button press in Scenario D" >&2
    exit 1
fi
kill -USR1 "$SIM_D"
wait_for "relay launched after idle-session button IRQ" 50 grep -q ':btn_irq$' "$PIDFILE_D"
PID_D="$(cut -d: -f1 "$PIDFILE_D")"

echo "=== Scenario E: Clean shutdown (zero orphan children) ==="
kill -TERM "$PD_D"
wait "$PD_D"
if kill -0 "$PID_D" 2>/dev/null; then
    echo "FAIL: orphan relay PID $PID_D still alive after panod SIGTERM" >&2
    exit 1
fi
[[ "$(stat_val "$STATS_D" rst)" -ge 1 ]]
kill "$SIM_D" && wait "$SIM_D" || true
echo "PASS: Scenarios D & E"

echo "ALL INTEGRATION TESTS PASSED"

#!/bin/bash
# Rerun benches C and H on v13 once the laptop is quiet (the first v13 pass ran beside other jobs: C and H stalled 158 ms and 493 ms).
# Waits for load1 < 80 and > 1.0 GB available for 5 minutes, takes the render lock so no render starts, then runs C and H fenced like run-v13.sh.
cd ~/quill
quiet() { l=$(cut -d' ' -f1 /proc/loadavg); a=$(awk '/MemAvailable/{print $2}' /proc/meminfo); awk -v l=$l -v a=$a 'BEGIN{exit !(l<80 && a>1000000)}'; }
until [ "$(date -u +%s)" -gt "$(date -u -d 2026-12-14T18:00:00Z +%s)" ]; do
  n=0; while quiet && [ $n -lt 10 ]; do n=$((n+1)); sleep 30; done
  if [ $n -ge 10 ]; then
    exec 9>/tmp/hk-render.lock; flock 9
    if quiet; then
      date -u +%FT%TZ > out-v13c.start; cut -d' ' -f1-3 /proc/loadavg >> out-v13c.start
      hold() { for s in user.slice system.slice init.scope; do sudo -n systemctl set-property --runtime $s AllowedCPUs=$1; done; }
      hold 0,6
      sudo -n systemd-run --wait --collect --quiet --slice=bench.slice -p AllowedCPUs=1-4,7-10 -p LimitMEMLOCK=infinity \
        -p User=$USER -p WorkingDirectory=$PWD -E HOME=$HOME -E PATH=$PATH -E IMG=img-v13 -E QEMU_LOCK=1 ./run-set.sh out-v13c C 1 H 2
      hold 0-4,6-10
      for c in 5 11; do echo performance | sudo -n tee /sys/devices/system/cpu/cpu$c/cpufreq/scaling_governor > /dev/null; done
      date -u +%FT%TZ >> out-v13c.start; echo V13CDONE > out-v13c.done; exit 0
    fi
    flock -u 9; exec 9>&-
  fi
  sleep 60
done
echo TIMEOUT > out-v13c.done
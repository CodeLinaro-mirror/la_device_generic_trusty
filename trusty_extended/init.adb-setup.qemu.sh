#!/system/bin/sh -e

# Loop until the kernel reports that netd has injected its
# custom policy-based routing rules (like 'unreachable').
# This strictly guarantees netd has finished its initialization
# of the IP routing tables.
while ! ip rule show | grep -q "unreachable"; do
    sleep 1
done

# Execute the command
ip rule add from all lookup main prio 31000

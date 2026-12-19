# Test phone and helpers (sourced by the other scripts). PHONE can be overridden: PHONE=192.168.1.40 tools/...
PHONE=${PHONE:-192.168.1.34}
SSH="ssh -o BatchMode=yes -o ConnectTimeout=10"
SCP="scp -o BatchMode=yes -o ConnectTimeout=10 -q"
AGENT='C:\Data\wp81Agent\wp81Agent.exe'
# Prints the agent log: on the microSD card if there is one (agent 0.8), otherwise in the agent folder.
LOGCMD='if exist D:\Documents\wp81Agent\wp81Agent.log (type D:\Documents\wp81Agent\wp81Agent.log) else type C:\Data\wp81Agent\wp81Agent.log'
# Drops the OpenSSH warnings.
quiet() { grep -v -i "post-quantum\|upgrade\|vulnerable\|openssh.com\|store now, decrypt later"; }
ph() { $SSH user@$PHONE "$@" 2>&1 | quiet; }

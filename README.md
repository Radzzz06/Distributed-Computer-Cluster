# courseproject

# courseproject

## Repository Structure

```
course-project/
├── Makefile                  # Vidushi
├── README.md                 # Vidushi
├── .gitignore                # Vidushi
├── common/
│   ├── protocol.h            # Vidushi
│   ├── types.h               # Vidushi
│   ├── net.c/.h              # Vidushi
│   ├── log.c/.h              # Vidushi
│   ├── discovery.c/.h        # Radhika
│   └── sha256.c/.h           # Radhika
├── scheduler/
│   ├── main.c                # Vidushi
│   ├── conn.c/.h             # Vidushi
│   ├── workers.c/.h          # Vidushi
│   ├── queue.c/.h            # Vidushi
│   ├── sched.c/.h            # Vidushi
│   ├── checkpoint.c/.h       # Vidushi
│   ├── events.c/.h           # Radhika
│   ├── outbuf.c/.h           # Radhika
│   ├── cancel.c/.h           # Radhika
│   ├── cache.c/.h            # Radhika
│   ├── deps.c/.h             # Radhika
│   └── cron.c/.h             # Radhika
├── worker/
│   ├── main.c                # Harsimran
│   ├── exec.c/.h             # Harsimran
│   ├── output.c/.h           # Harsimran
│   ├── telemetry.c/.h        # Harsimran
│   ├── cache.c/.h            # Harsimran
│   └── checkpoint.c/.h       # Harsimran
├── client/
│   ├── main.c                # Radhika
│   ├── commands.c/.h         # Radhika
│   └── display.c/.h          # Radhika
└── tests/
    ├── jobs/                 # Radhika Test programs
    ├── m1.sh to m4.sh        # Radhika
    └── README.md             # Radhika
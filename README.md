# courseproject

## Build

```
make            # builds bin/scheduler, bin/worker and bin/client
make clean
```

## Run

```
./bin/scheduler <port> <FIFO|PRIORITY> [-discovery-port <port>]
./bin/worker [<scheduler_ip> <scheduler_port>] -cores <num> -ram <MB> [-gpu <num>] [-discovery-port <port>]
./bin/client [<scheduler_ip> <scheduler_port>] [-user <username>] [-discovery-port <port>]
```

Workers and clients find the scheduler with UDP discovery first. The IP and port are only a
fallback. Run the worker with `sudo` so jobs are dropped to the `nobody` user. Type `drain`
(or press Ctrl+C) in a worker to let it finish its jobs and leave.

Several workers on one machine should each get their own cache folder:

```
OSN_CACHE_DIR=cache1 ./bin/worker -cores 2 -ram 1024
OSN_CACHE_DIR=cache2 OSN_CACHE_SIZE_MB=2 ./bin/worker -cores 2 -ram 1024
```

Client commands: `nodes`, `submit`, `status`, `logs [-f]`, `cancel`, `migrate`, `crons`,
`cancel-cron`, `help`, `exit`.

## Repository Structure

```
course-project/
├── Makefile                  # Vidushi
├── README.md                 # Vidushi
├── .gitignore                # Radhika
├── common/
│   ├── protocol.h            # Vidushi  message types and constants
│   ├── types.h               # Vidushi  job_t, worker_t, cron_t
│   ├── net.c/.h              # Vidushi  framed send/receive
│   ├── log.c/.h              # Vidushi  log_line() with timestamps
│   ├── discovery.c/.h        # Radhika  UDP discovery
│   └── sha256.c/.h           # Radhika
├── scheduler/
│   ├── main.c                # Vidushi  poll() loop and 1 s tick
│   ├── conn.c/.h             # Vidushi  connections, framing, login
│   ├── workers.c/.h          # Vidushi  registration, heartbeats, job results
│   ├── queue.c/.h            # Vidushi  job table and bounded queue
│   ├── sched.c/.h            # Vidushi  scheduling pass, preemption, quotas
│   ├── commands.c/.h         # Vidushi  nodes, submit, status, migrate
│   ├── checkpoint.c/.h       # Vidushi  latest checkpoint per job
│   ├── events.c/.h           # Radhika  [Event] messages to owners
│   ├── outbuf.c/.h           # Radhika  64 KB output buffer, logs -f
│   ├── cancel.c/.h           # Radhika
│   ├── cache.c/.h            # Radhika  hashes and binary transfer
│   ├── dependencies.c/.h     # Radhika  -depends-on and groups
│   └── cron.c/.h             # Radhika
├── worker/
│   ├── main.c                # Harsimran  args, register, drain, reconnect
│   ├── sched_link.c/.h       # Harsimran  connection to the scheduler
│   ├── runner.c/.h           # Harsimran  assigned jobs and their threads
│   ├── exec.c/.h             # Harsimran  fork/exec, limits, output, diagnosis
│   ├── resources.c/.h        # Harsimran  cores, RAM, per-process usage
│   ├── telemetry.c/.h        # Harsimran  heartbeats
│   ├── cache.c/.h            # Harsimran  program cache with LRU eviction
│   └── checkpoint.c/.h       # Harsimran
├── client/
│   ├── main.c                # Radhika
│   ├── commands.c/.h         # Radhika
│   └── display.c/.h          # Radhika
└── tests/
    └── discovery_test.c      # Radhika
```

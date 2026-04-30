# Multithreaded Web Crawler (C)

A small project in C that does three things:

- Crawls websites — downloads pages and follows their links.
- Indexes them — turns each page into a list of words and saves it.
- Searches them — lets you type a word and see which pages contain it.

It's three separate programs (crawler, indexer, query) that talk to each other over a UNIX socket.

## Team Members & Who Did What

| Person | Part | Files |
|--------|------|-------|
| **Person A** | Queue + Visited Set | `src/bqueue.c`, `src/bqueue.h`, `src/visited.c`, `src/visited.h` |
| **Person B** | Crawler + HTML Parser | `src/crawler_main.c`, `src/url.c`, `src/url.h`, `src/parse.c`, `src/parse.h` |
| **Person C** | Indexer + Query + IPC + Logging | `src/indexer_main.c`, `src/query_main.c`, `src/ipc.c`, `src/ipc.h`, `src/log.c`, `src/log.h` |

## Files

```
crawler/
  Makefile          how to build
  README.md         this file
  src/              all the C source code
    bqueue.c/.h     the queue of URLs to crawl (thread-safe) — Person A
    visited.c/.h    keeps track of URLs we've already seen — Person A
    url.c/.h        cleans up and resolves URLs — Person B
    parse.c/.h      pulls links out of HTML — Person B
    ipc.c/.h        socket helpers for crawler <-> indexer — Person C
    log.c/.h        timestamped log messages — Person C
    crawler_main.c  the crawler program — Person B
    indexer_main.c  the indexer program — Person C
    query_main.c    the query/search program — Person C
```

## What you need installed

- `gcc`, `make`, `pthread` (already on Linux/macOS)
- `libcurl` development headers

**On Ubuntu / Debian / GitHub Codespaces / WSL:**
```
sudo apt-get update
sudo apt-get install -y build-essential libcurl4-openssl-dev
```

**On macOS:**
```
xcode-select --install
```

## Build

```
cd crawler
make
```

This creates three programs in `bin/`: `crawler`, `indexer`, `query`.

To clean up:
```
make clean
```

## Run it (the easy way)

One command runs the crawler and indexer together:
```
make run SEED=https://example.com DEPTH=1 PAGES=5 THREADS=4
```

Then start the search prompt:
```
./bin/query --index data/index
```

You'll see:
```
query>
```

Type a word and press Enter:
```
query> example
Found 2 matching documents (AND across terms):
0 https://example.com/
1 https://iana.org/domains
query> quit
```

That's it.

## Run it (manually, in three terminals)

If you want to run each program yourself:

**Terminal 1 — start the indexer first**
```
./bin/indexer --ipc /tmp/crawl.sock --out data/index
```

**Terminal 2 — start the crawler**
```
./bin/crawler --seed https://example.com --max-depth 2 --max-pages 50 \
              -t 8 --out data --ipc /tmp/crawl.sock
```

Then press `Ctrl+C` in Terminal 1 so the indexer saves the index.

**Terminal 3 — search**
```
./bin/query --index data/index
```

## Command flags

```
crawler --seed <url> --max-depth <D> --max-pages <N> -t <threads> --out <dir> --ipc <path>
indexer --ipc <path> --out <dir>
query   --index <dir> [term1 term2 ...]
```

Add `--help` to any program to see the same info.

## How it works (short version)

**Crawler (Person B).** It keeps a list of URLs to visit. Several worker threads pull URLs off that list at the same time, download the page with libcurl, save it to disk, and add any new links from the page back onto the list. A "visited" set (Person A) makes sure no URL is downloaded twice. After each page is saved it tells the indexer about it.

**Indexer (Person C).** It listens on a UNIX socket. When the crawler sends a "here's a new page" message, the indexer reads the page, splits it into words, and remembers which page each word appeared in. When the crawler disconnects (or you press Ctrl+C), the indexer writes everything to disk.

**Query (Person C).** It loads the saved index and lets you type words. It finds every page that contains all the words you typed (an AND search) and prints the URLs.

## What the indexer saves

In `data/index/`:
- `docs.tsv` — list of pages (id, url, file, depth)
- `dict.tsv` — every unique word and where to find its page list
- `postings.bin` — for each word, the list of page IDs that contain it

In `data/pages/`:
- `0.html`, `1.html`, … — the saved web pages

## What you'll see in the logs

The crawler prints one line per page it downloads, then a summary at the end:
```
=== Crawl summary ===
  pages fetched : 47
  pages failed  : 1
  links skipped : 132   (already visited)
  unique URLs   : 180
  max queue size: 134 / 4096
  runtime       : 4.83s
```

The indexer prints messages like:
```
indexer listening on /tmp/crawl.sock
accepted crawler connection
crawler disconnected; flushing index
flushed: docs=47 terms=8231
```

## Common problems

**`fatal error: curl/curl.h: No such file or directory`**
You haven't installed libcurl yet. Run the `apt-get install` line above.

**`bash: cd: crawler: No such file or directory`**
You're already inside the `crawler` folder. Just run `make` directly.

**Query says "could not open data/index/docs.tsv"`**
The crawler hasn't run yet, or the index folder is empty. Run `make run SEED=...` first.
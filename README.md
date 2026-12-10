# qt-multithreaded-server
[![Quality Gate Status](https://sonarcloud.io/api/project_badges/measure?project=NetResultsIT_qt-multithreaded-server&metric=alert_status)](https://sonarcloud.io/summary/new_code?id=NetResultsIT_qt-multithreaded-server)
[![Coverage](https://sonarcloud.io/api/project_badges/measure?project=NetResultsIT_qt-multithreaded-server&metric=coverage)](https://sonarcloud.io/summary/new_code?id=NetResultsIT_qt-multithreaded-server)
[![Coverage workflow](https://github.com/NetResultsIT/qt-multithreaded-server/actions/workflows/coverage.yml/badge.svg)](https://github.com/NetResultsIT/qt-multithreaded-server/actions/workflows/coverage.yml)

A Qt TCP/TLS server that hands each client connection to a worker object (`NrServerWorker` or a subclass) running
on a thread of a pool (`NRThreadPool`), with optional limits on the number of clients and on their inactivity.

## Use
Include `src/mtserver.pri` in your qmake project. It needs the thread pool of
[qt-threadpool](https://github.com/netresultsit/qt-threadpool) in `src/ext/tpool` (`deps.json`), for example
`git clone https://github.com/netresultsit/qt-threadpool src/ext/tpool`. Configure the server with `NrServerConfig`
and create a `MultiThreadedServer<YourWorker>`; `tester/server/echo_server` is an example.

## Tests
`tests/tst_mtserver` (Qt Test): `qmake && make && ./tst_mtserver`. It connects clients on the loopback interface and
checks the echo through a worker thread, the connection and disconnection signals, the hard and soft client limits,
the inactivity timeout, the port binding and a TLS connection with the test certificate of `src/ssl`.

`scripts/coverage.sh <build dir>` builds it with clang source-based coverage, runs it and writes the report of `src/`
into the build folder (needs clang and llvm; on Linux also `libclang-rt-dev`). The workflow
`.github/workflows/coverage.yml` runs it on every push to master and every pull request and sends the result to
SonarQube Cloud.

## License
MIT, see `LICENSE`.

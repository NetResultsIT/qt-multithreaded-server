# Tests of the multi-threaded server: build with qmake and make, run ./tst_mtserver.
# Needs the thread pool in src/ext/tpool (deps.json; e.g. git clone https://github.com/netresultsit/qt-threadpool src/ext/tpool).
QT += testlib network
QT -= gui

CONFIG += console testcase warn_on c++17
CONFIG -= app_bundle

TARGET = tst_mtserver
TEMPLATE = app

include(../../src/mtserver.pri)

# the test certificate and key of the repository
DEFINES += MTS_TEST_CERT_DIR=\\\"$$clean_path($$PWD/../../src/ssl)\\\"

SOURCES += tst_mtserver.cpp

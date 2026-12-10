// Tests of MultiThreadedServer and SslServer with real sockets on the loopback interface: a client connects, its data
// goes to a worker on a thread of the pool and comes back, and the server reports connections, disconnections and the
// configured limits through its signals.

#include <QtTest>
#include <QAtomicPointer>
#include <QSslSocket>
#include <QTcpServer>
#include <QTcpSocket>

#include "mthreadserver.h"

#ifndef MTS_TEST_CERT_DIR
#error "MTS_TEST_CERT_DIR must name the folder of test_cacert.pem and test_privkey.pem"
#endif

// the thread in which a worker handled data last
static QAtomicPointer<QThread> s_workerThread;

// sends back what it receives
class EchoWorker : public NrServerWorker
{
    Q_OBJECT
public:
    explicit EchoWorker(QTcpSocket *i_sock) : NrServerWorker(i_sock) {}

public slots:
    void handleClientData() override
    {
        s_workerThread.storeRelease(QThread::currentThread());
        m_sock->write(m_sock->readAll());
        m_sock->flush();
    }
};

// gives the tests the port chosen by the server
class TestServer : public MultiThreadedServer<EchoWorker>
{
public:
    using MultiThreadedServer<EchoWorker>::MultiThreadedServer;
    quint16 port() const { return m_pSslServer->serverPort(); }
};

// a client that collects what it receives
class Client
{
public:
    explicit Client(QTcpSocket *i_sock = new QTcpSocket) : m_sock(i_sock)
    {
        QObject::connect(m_sock.get(), &QTcpSocket::readyRead, [this]() { m_received += m_sock->readAll(); });
    }
    QTcpSocket *socket() { return m_sock.get(); }
    QByteArray received() const { return m_received; }
    void clear() { m_received.clear(); }

private:
    std::unique_ptr<QTcpSocket> m_sock;
    QByteArray m_received;
};

class TestMtServer : public QObject
{
    Q_OBJECT

    // plain TCP on the loopback interface, a port chosen by the system
    static NrServerConfig plainConfig()
    {
        NrServerConfig cfg;
        cfg.serverAddress = QHostAddress::LocalHost;
        cfg.portBindingPolicy = NrServerConfig::E_BindToSpecificPort;
        cfg.serverPort = 0;
        cfg.disableEncryption = true;
        return cfg;
    }

    // a server whose workers are deleted when their client disconnects, as the users of the library do
    static std::unique_ptr<TestServer> startServer(const NrServerConfig &cfg, quint16 threads = 2)
    {
        std::unique_ptr<TestServer> server(new TestServer(cfg, nullptr, nullptr, threads));
        QObject::connect(server.get(), &QMultiThreadedServer::clientDisconnected,
                         [](NrServerWorker *w) { if (w) w->deleteLater(); });
        return server;
    }

    static void connectClient(Client &c, quint16 port)
    {
        c.socket()->connectToHost(QHostAddress::LocalHost, port);
    }

private slots:
    void initTestCase()
    {
        // TLS only through OpenSSL: the Secure Transport backend of macOS imports the server key into the user's
        // keychain (and asks to use it). Set before the first QSslSocket is created.
        if (QSslSocket::availableBackends().contains(QStringLiteral("openssl")))
            QSslSocket::setActiveBackend(QStringLiteral("openssl"));
    }

    void init()
    {
        s_workerThread.storeRelease(nullptr);
    }

    void test_dataIsEchoedByAWorkerOnAPoolThread()
    {
        auto server = startServer(plainConfig());
        QSignalSpy connected(server.get(), &QMultiThreadedServer::clientConnected);
        QVERIFY(server->listen());
        QVERIFY(server->port() > 0);

        Client c;
        connectClient(c, server->port());
        QTRY_COMPARE(connected.count(), 1);
        QCOMPARE(server->connectedClients(), 1);
        QVERIFY(connected.at(0).at(0).value<NrServerWorker*>() != nullptr);

        c.socket()->write("hello");
        QTRY_COMPARE(c.received(), QByteArray("hello"));
        QThread *workerThread = s_workerThread.loadAcquire();
        QVERIFY(workerThread != nullptr);
        QVERIFY(workerThread != QThread::currentThread());

        c.socket()->disconnectFromHost();
        QSignalSpy disconnected(server.get(), &QMultiThreadedServer::clientDisconnected);
        QTRY_COMPARE(disconnected.count(), 1);
    }

    void test_disconnectionIsReportedWithItsWorker()
    {
        auto server = startServer(plainConfig());
        QSignalSpy connected(server.get(), &QMultiThreadedServer::clientConnected);
        QSignalSpy disconnected(server.get(), &QMultiThreadedServer::clientDisconnected);
        QVERIFY(server->listen());

        Client c;
        connectClient(c, server->port());
        QTRY_COMPARE(connected.count(), 1);

        c.socket()->disconnectFromHost();
        QTRY_COMPARE(disconnected.count(), 1);
        QCOMPARE(disconnected.at(0).at(0).value<NrServerWorker*>(), connected.at(0).at(0).value<NrServerWorker*>());
        QCOMPARE(server->connectedClients(), 0);
    }

    void test_clientsBeyondTheHardLimitAreRejected()
    {
        NrServerConfig cfg = plainConfig();
        cfg.allowedClientsHardLimit = 1;
        auto server = startServer(cfg);
        QSignalSpy connected(server.get(), &QMultiThreadedServer::clientConnected);
        QSignalSpy rejected(server.get(), &QMultiThreadedServer::clientRejected);
        QVERIFY(server->listen());

        Client first, second;
        connectClient(first, server->port());
        QTRY_COMPARE(connected.count(), 1);
        connectClient(second, server->port());
        QTRY_COMPARE(rejected.count(), 1);
        QTRY_COMPARE(second.socket()->state(), QAbstractSocket::UnconnectedState);
        QCOMPARE(connected.count(), 1);
        QCOMPARE(server->connectedClients(), 1);

        // the first client is still served
        first.socket()->write("still here");
        QTRY_COMPARE(first.received(), QByteArray("still here"));

        QSignalSpy disconnected(server.get(), &QMultiThreadedServer::clientDisconnected);
        first.socket()->disconnectFromHost();
        QTRY_COMPARE(disconnected.count(), 1);
    }

    void test_softLimitWarnsAndStillAccepts()
    {
        NrServerConfig cfg = plainConfig();
        cfg.allowedClientsSoftLimit = 1;
        auto server = startServer(cfg);
        QSignalSpy connected(server.get(), &QMultiThreadedServer::clientConnected);
        QSignalSpy exhausting(server.get(), &QMultiThreadedServer::clientConnectionsExhausting);
        QVERIFY(server->listen());

        Client first, second;
        connectClient(first, server->port());
        QTRY_COMPARE(connected.count(), 1);
        QCOMPARE(exhausting.count(), 0);
        connectClient(second, server->port());
        QTRY_COMPARE(connected.count(), 2);
        QCOMPARE(exhausting.count(), 1);
        QCOMPARE(exhausting.at(0).at(0).toInt(), 1); // the clients connected when the new one arrived
        QCOMPARE(server->connectedClients(), 2);

        second.socket()->write("second");
        QTRY_COMPARE(second.received(), QByteArray("second"));

        QSignalSpy disconnected(server.get(), &QMultiThreadedServer::clientDisconnected);
        first.socket()->disconnectFromHost();
        second.socket()->disconnectFromHost();
        QTRY_COMPARE(disconnected.count(), 2);
        QCOMPARE(server->connectedClients(), 0);
    }

    void test_idleClientIsDisconnected()
    {
        NrServerConfig cfg = plainConfig();
        cfg.allowedInactivitySeconds = 1;
        auto server = startServer(cfg);
        QSignalSpy connected(server.get(), &QMultiThreadedServer::clientConnected);
        QSignalSpy disconnected(server.get(), &QMultiThreadedServer::clientDisconnected);
        QVERIFY(server->listen());

        Client c;
        connectClient(c, server->port());
        QTRY_COMPARE(connected.count(), 1);
        // the check runs every second and closes a connection idle for more than allowedInactivitySeconds
        QTRY_COMPARE_WITH_TIMEOUT(c.socket()->state(), QAbstractSocket::UnconnectedState, 6000);
        QTRY_COMPARE(disconnected.count(), 1);
        QCOMPARE(server->connectedClients(), 0);
    }

    void test_activeClientIsNotDisconnected()
    {
        NrServerConfig cfg = plainConfig();
        cfg.allowedInactivitySeconds = 1;
        auto server = startServer(cfg);
        QSignalSpy connected(server.get(), &QMultiThreadedServer::clientConnected);
        QVERIFY(server->listen());

        Client c;
        connectClient(c, server->port());
        QTRY_COMPARE(connected.count(), 1);
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 3500) {
            c.socket()->write("x");
            QTest::qWait(250);
            QCOMPARE(c.socket()->state(), QAbstractSocket::ConnectedState);
        }
        QTRY_VERIFY(c.received().size() > 0);

        QSignalSpy disconnected(server.get(), &QMultiThreadedServer::clientDisconnected);
        c.socket()->disconnectFromHost();
        QTRY_COMPARE(disconnected.count(), 1);
    }

    void test_portRangeSkipsABusyPort()
    {
        QTcpServer blocker;
        QVERIFY(blocker.listen(QHostAddress::LocalHost, 0));
        const quint16 busy = blocker.serverPort();
        QVERIFY(busy < 65000);

        NrServerConfig cfg = plainConfig();
        cfg.portBindingPolicy = NrServerConfig::E_BindUsingPortRange;
        cfg.serverMinPort = busy;
        cfg.serverMaxPort = busy + 50;
        auto server = startServer(cfg);
        QVERIFY(server->listen());
        QVERIFY(server->port() > busy);
        QVERIFY(server->port() < busy + 50);
    }

    void test_portRangeIncludesTheMaxPort()
    {
        // a free port, used as the whole range: min == max
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
        const quint16 port = probe.serverPort();
        probe.close();

        NrServerConfig cfg = plainConfig();
        cfg.portBindingPolicy = NrServerConfig::E_BindUsingPortRange;
        cfg.serverMinPort = port;
        cfg.serverMaxPort = port;
        auto server = startServer(cfg);
        QVERIFY(server->listen());
        QCOMPARE(server->port(), port);
    }

    void test_sslServerListenOnARangeIncludesBothEnds()
    {
        QTcpServer blocker;
        QVERIFY(blocker.listen(QHostAddress::LocalHost, 0));
        const quint16 busy = blocker.serverPort();
        QVERIFY(busy < 65000);

        // the busy port is skipped, the free max port is taken
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost, busy + 1) || probe.listen(QHostAddress::LocalHost, 0));
        const quint16 next = probe.serverPort();
        probe.close();
        if (next != busy + 1)
            QSKIP("the port after the busy one is in use");

        SslServer server(plainConfig());
        QVERIFY(server.listen(QHostAddress::LocalHost, busy, next));
        QCOMPARE(server.serverPort(), next);
        server.close();

        // a range of the busy port only fails
        QVERIFY(!server.listen(QHostAddress::LocalHost, busy, busy));
    }

    void test_busySpecificPortFails()
    {
        QTcpServer blocker;
        QVERIFY(blocker.listen(QHostAddress::LocalHost, 0));

        NrServerConfig cfg = plainConfig();
        cfg.serverPort = blocker.serverPort();
        auto server = startServer(cfg);
        QVERIFY(!server->listen());
    }

    void test_connectionStatsCountTheClientsOfEachThread()
    {
        auto server = startServer(plainConfig(), 2);
        server->setThreadAssignementPolicy(NRThreadPool::RoundRobinPolicy);
        QSignalSpy connected(server.get(), &QMultiThreadedServer::clientConnected);
        QSignalSpy disconnected(server.get(), &QMultiThreadedServer::clientDisconnected);
        QVERIFY(server->listen());

        Client first, second;
        connectClient(first, server->port());
        connectClient(second, server->port());
        QTRY_COMPARE(connected.count(), 2);
        QList<int> perThread = server->getConnectionStats().values();
        std::sort(perThread.begin(), perThread.end());
        QCOMPARE(perThread, QList<int>({1, 1}));

        first.socket()->disconnectFromHost();
        second.socket()->disconnectFromHost();
        QTRY_COMPARE(disconnected.count(), 2);
        // the workers are deleted (see startServer), which frees their place in the pool
        QTRY_COMPARE(server->getConnectionStats().values(), QList<int>({0, 0}));
    }

    void test_tlsClientIsServedWithTheTestCertificate()
    {
        if (QSslSocket::activeBackend() != QStringLiteral("openssl") || !QSslSocket::supportsSsl())
            QSKIP("TLS is tested only with Qt's OpenSSL backend (Secure Transport would use the keychain)");
        NrServerConfig cfg = plainConfig();
        cfg.disableEncryption = false;
        cfg.certfile = QStringLiteral(MTS_TEST_CERT_DIR "/test_cacert.pem");
        cfg.keyfile = QStringLiteral(MTS_TEST_CERT_DIR "/test_privkey.pem");
        auto server = startServer(cfg);
        QSignalSpy connected(server.get(), &QMultiThreadedServer::clientConnected);
        QVERIFY(server->listen());

        // the test certificate is self-signed and expired: the client does not verify it
        QSslSocket *ssl = new QSslSocket;
        ssl->setPeerVerifyMode(QSslSocket::VerifyNone);
        Client c(ssl);
        ssl->connectToHostEncrypted(QStringLiteral("127.0.0.1"), server->port());
        QTRY_VERIFY_WITH_TIMEOUT(ssl->isEncrypted(), 10000);
        QCOMPARE(connected.count(), 1);

        ssl->write("over tls");
        QTRY_COMPARE(c.received(), QByteArray("over tls"));

        QSignalSpy disconnected(server.get(), &QMultiThreadedServer::clientDisconnected);
        ssl->disconnectFromHost();
        QTRY_COMPARE(disconnected.count(), 1);
    }
};

QTEST_GUILESS_MAIN(TestMtServer)
#include "tst_mtserver.moc"

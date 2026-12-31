#pragma once
// A tiny HTTP/1.1 server on 127.0.0.1 for the downloader tests. Routes are set per test; each answers one request.

#include <QByteArray>
#include <QHash>
#include <QTcpServer>
#include <QTcpSocket>
#include <functional>

struct HttpRequest {
    QByteArray method, path;
    QHash<QByteArray, QByteArray> headers;   // lower-case names
};

class HttpServer : public QTcpServer
{
public:
    using Handler = std::function<void(const HttpRequest &, QTcpSocket *)>;

    HttpServer() { listen(QHostAddress::LocalHost); }
    QByteArray base() const { return "http://127.0.0.1:" + QByteArray::number(serverPort()); }
    void route(const QByteArray &path, Handler h) { m_routes.insert(path, std::move(h)); }
    QList<HttpRequest> requests;

    // Sends `body` with status 200, or 206 for a satisfiable Range request when `honourRange`.
    static void sendBody(const HttpRequest &req, QTcpSocket *s, const QByteArray &body, bool honourRange = true,
                         qint64 cutAfter = -1)
    {
        qint64 from = 0;
        QByteArray status = "200 OK", extra;
        const QByteArray range = req.headers.value("range");
        if (honourRange && range.startsWith("bytes=") && range.endsWith('-')) {
            from = range.mid(6, range.size() - 7).toLongLong();
            status = "206 Partial Content";
            extra = "Content-Range: bytes " + QByteArray::number(from) + '-' + QByteArray::number(body.size() - 1) + '/'
                  + QByteArray::number(body.size()) + "\r\n";
        }
        const QByteArray part = body.mid(from);
        s->write("HTTP/1.1 " + status + "\r\nContent-Length: " + QByteArray::number(part.size()) + "\r\n" + extra
                 + "Connection: close\r\n\r\n");
        s->write(cutAfter >= 0 ? part.left(cutAfter) : part);
        s->flush();
        s->disconnectFromHost();
    }
    static void redirect(QTcpSocket *s, const QByteArray &to)
    {
        s->write("HTTP/1.1 302 Found\r\nLocation: " + to + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        s->disconnectFromHost();
    }

protected:
    void incomingConnection(qintptr fd) override
    {
        auto *s = new QTcpSocket(this);
        s->setSocketDescriptor(fd);
        auto *buf = new QByteArray;
        QObject::connect(s, &QTcpSocket::readyRead, s, [this, s, buf] {
            *buf += s->readAll();
            const qsizetype end = buf->indexOf("\r\n\r\n");
            if (end < 0) return;
            HttpRequest req;
            const QList<QByteArray> lines = buf->left(end).split('\n');
            const QList<QByteArray> first = lines.value(0).trimmed().split(' ');
            req.method = first.value(0);
            req.path = first.value(1);
            for (qsizetype i = 1; i < lines.size(); ++i) {
                const qsizetype c = lines[i].indexOf(':');
                if (c > 0) req.headers.insert(lines[i].left(c).trimmed().toLower(), lines[i].mid(c + 1).trimmed());
            }
            requests << req;
            buf->clear();
            if (auto h = m_routes.value(req.path)) h(req, s);
            else { s->write("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"); s->disconnectFromHost(); }
        });
        QObject::connect(s, &QTcpSocket::disconnected, s, [s, buf] { delete buf; s->deleteLater(); });
    }

private:
    QHash<QByteArray, Handler> m_routes;
};

#pragma once
// A network manager that answers every request with one made-up reply, for answers a real server can't produce, such as
// a final address that differs from the requested one without any redirect being announced.

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>

class FakeReply : public QNetworkReply
{
public:
    FakeReply(const QNetworkRequest &req, const QUrl &finalUrl, const QByteArray &body, QObject *parent)
        : QNetworkReply(parent), m_body(body)
    {
        setRequest(req);
        setUrl(finalUrl);
        setOperation(QNetworkAccessManager::GetOperation);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
        open(QIODevice::ReadOnly);
        QTimer::singleShot(0, this, [this] {
            emit metaDataChanged();
            if (m_aborted) return;
            emit readyRead();
            if (m_aborted) return;
            setFinished(true);
            emit finished();
        });
    }
    void abort() override { m_aborted = true; }
    qint64 bytesAvailable() const override { return m_body.size() - m_at + QNetworkReply::bytesAvailable(); }
    bool isSequential() const override { return true; }

protected:
    qint64 readData(char *out, qint64 max) override
    {
        const qint64 n = qMin(max, qint64(m_body.size()) - m_at);
        if (n <= 0) return -1;
        memcpy(out, m_body.constData() + m_at, size_t(n));
        m_at += n;
        return n;
    }

private:
    QByteArray m_body;
    qint64 m_at = 0;
    bool m_aborted = false;
};

class FakeNetwork : public QNetworkAccessManager
{
public:
    FakeNetwork(const QUrl &finalUrl, const QByteArray &body) : m_final(finalUrl), m_body(body) {}

protected:
    QNetworkReply *createRequest(Operation, const QNetworkRequest &req, QIODevice *) override
    {
        return new FakeReply(req, m_final, m_body, this);
    }

private:
    QUrl m_final;
    QByteArray m_body;
};

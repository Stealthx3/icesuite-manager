#include "version.h"
#include <QTest>

using icesuite::compareVersions;

class TstVersion : public QObject
{
    Q_OBJECT
private slots:
    void order_data()
    {
        QTest::addColumn<QString>("a");
        QTest::addColumn<QString>("b");
        QTest::addColumn<int>("sign");
        QTest::newRow("equal") << "1.0.0" << "1.0.0" << 0;
        QTest::newRow("patch") << "1.0.1" << "1.0.0" << 1;
        QTest::newRow("numeric not lexical") << "1.10.0" << "1.9.0" << 1;
        QTest::newRow("pre below release") << "1.0.0-alpha.1" << "1.0.0" << -1;
        QTest::newRow("pre numeric") << "1.0.0-alpha.10" << "1.0.0-alpha.2" << 1;
        QTest::newRow("alpha below beta") << "1.0.0-alpha.9" << "1.0.0-beta.1" << -1;
        QTest::newRow("build ignored") << "1.0.0+abc" << "1.0.0" << 0;
        QTest::newRow("invalid below valid") << "banana" << "0.0.1" << -1;
    }
    void order()
    {
        QFETCH(QString, a); QFETCH(QString, b); QFETCH(int, sign);
        const int c = compareVersions(a, b);
        QCOMPARE((c > 0) - (c < 0), sign);
        QCOMPARE(-((compareVersions(b, a) > 0) - (compareVersions(b, a) < 0)), sign);
    }
};

QTEST_GUILESS_MAIN(TstVersion)
#include "tst_version.moc"

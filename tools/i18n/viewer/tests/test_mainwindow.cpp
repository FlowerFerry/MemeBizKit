#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QMainWindow>
#include <QMessageBox>
#include <QMetaObject>
#include <QModelIndex>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUuid>
#include <QVariant>
#include <QWidget>

#include "mainwindow.h"
#include "translationmodel.h"

namespace {

QString uniqueConnectionName(const char *prefix)
{
    return QString::fromLatin1(prefix) + QLatin1Char('_') +
           QUuid::createUuid().toString(QUuid::WithoutBraces);
}

bool createDatabase(const QString &path, QString *error)
{
    const QString connection = uniqueConnectionName("setup");
    bool ok = false;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                     connection);
        db.setDatabaseName(path);
        if (!db.open()) {
            if (error)
                *error = db.lastError().text();
        } else {
            const QStringList statements = {
                QStringLiteral(
                    "CREATE TABLE i18n_language ("
                    "lang TEXT PRIMARY KEY, "
                    "plural_rule TEXT NOT NULL DEFAULT '') WITHOUT ROWID"),
                QStringLiteral(
                    "CREATE TABLE i18n_message ("
                    "lang TEXT NOT NULL, "
                    "ctx TEXT NOT NULL DEFAULT '', "
                    "msgid TEXT NOT NULL, "
                    "form INTEGER NOT NULL DEFAULT 0, "
                    "msgstr TEXT NOT NULL, "
                    "PRIMARY KEY (lang, ctx, msgid, form)) WITHOUT ROWID"),
                QStringLiteral(
                    "INSERT INTO i18n_language(lang, plural_rule) VALUES "
                    "('en', 'nplurals=2; plural=n != 1;')"),
                QStringLiteral(
                    "INSERT INTO i18n_language(lang, plural_rule) VALUES "
                    "('zh-CN', 'nplurals=1; plural=0;')"),
                QStringLiteral(
                    "INSERT INTO i18n_message(lang, ctx, msgid, form, msgstr) "
                    "VALUES ('en', '', 'File', 0, 'en-File')"),
                QStringLiteral(
                    "INSERT INTO i18n_message(lang, ctx, msgid, form, msgstr) "
                    "VALUES ('en', '', 'Open', 0, 'en-Open')"),
                QStringLiteral(
                    "INSERT INTO i18n_message(lang, ctx, msgid, form, msgstr) "
                    "VALUES ('zh-CN', '', 'File', 0, 'zh-File')"),
                QStringLiteral(
                    "INSERT INTO i18n_message(lang, ctx, msgid, form, msgstr) "
                    "VALUES ('zh-CN', '', 'Open', 0, 'zh-Open')"),
            };

            ok = true;
            QSqlQuery query(db);
            for (const QString &sql : statements) {
                if (!query.exec(sql)) {
                    ok = false;
                    if (error)
                        *error = query.lastError().text();
                    break;
                }
            }
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connection);
    return ok;
}

QString queryValue(const QString &path, const QString &sql)
{
    const QString connection = uniqueConnectionName("query");
    QString value;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                     connection);
        db.setDatabaseName(path);
        if (!db.open()) {
            value = QStringLiteral("OPEN ERROR: ") + db.lastError().text();
        } else {
            QSqlQuery query(db);
            if (!query.exec(sql)) {
                value = QStringLiteral("QUERY ERROR: ") + query.lastError().text();
            } else if (query.next()) {
                value = query.value(0).toString();
            }
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connection);
    return value;
}

int findRow(TranslationModel *model, const QString &lang, const QString &msgid)
{
    for (int row = 0; row < model->rowCount(); ++row) {
        const TranslationRow *r = model->rowAt(row);
        if (r && r->lang == lang && r->msgid == msgid)
            return row;
    }
    return -1;
}

QString visibleMsgstr(TranslationModel *model, const QString &lang,
                      const QString &msgid)
{
    const int row = findRow(model, lang, msgid);
    if (row < 0)
        return QStringLiteral("<missing row>");
    const TranslationRow *r = model->rowAt(row);
    return r ? r->msgstr : QStringLiteral("<null row>");
}

bool editRow(TranslationModel *model, const QString &lang, const QString &msgid,
             const QString &text)
{
    const int row = findRow(model, lang, msgid);
    if (row < 0)
        return false;
    const QModelIndex index = model->index(row, TranslationModel::ColMsgstr);
    return model->setData(index, text, Qt::EditRole);
}

bool executeExternalSql(const QString &path, const QString &sql, QString *error)
{
    const QString connection = uniqueConnectionName("external");
    bool ok = false;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                     connection);
        db.setDatabaseName(path);
        if (!db.open()) {
            if (error)
                *error = db.lastError().text();
        } else {
            QSqlQuery query(db);
            ok = query.exec(sql);
            if (!ok && error)
                *error = query.lastError().text();
            db.close();
        }
    }
    QSqlDatabase::removeDatabase(connection);
    return ok;
}

} // namespace

class DialogResponder
{
public:
    enum Choice {
        Cancel,
        Discard
    };

    explicit DialogResponder(Choice choice)
        : m_choice(choice)
        , m_timer(new QTimer)
    {
        QObject::connect(m_timer, &QTimer::timeout, [this]() { handle(); });
        m_timer->start(10);
    }

    ~DialogResponder()
    {
        m_timer->stop();
        delete m_timer;
    }

    int unsavedPrompts() const { return m_unsaved; }
    int deletePrompts() const { return m_delete; }

private:
    void handle()
    {
        QMessageBox *box = qobject_cast<QMessageBox *>(
            QApplication::activeModalWidget());
        if (!box) {
            const QWidgetList widgets = QApplication::topLevelWidgets();
            for (QWidget *widget : widgets) {
                QMessageBox *candidate = qobject_cast<QMessageBox *>(widget);
                if (candidate && candidate->isVisible()) {
                    box = candidate;
                    break;
                }
            }
        }
        if (!box || !box->isVisible())
            return;

        const QString text = box->text();
        if (text.contains(QStringLiteral("unsaved"), Qt::CaseInsensitive) ||
            text.contains(QStringLiteral("discard"), Qt::CaseInsensitive)) {
            ++m_unsaved;
            QAbstractButton *button = box->button(
                m_choice == Cancel ? QMessageBox::Cancel : QMessageBox::Discard);
            if (button)
                button->click();
            else
                box->reject();
            return;
        }

        if (text.contains(QStringLiteral("Delete every"), Qt::CaseInsensitive) ||
            text.contains(QStringLiteral("cannot be undone"), Qt::CaseInsensitive)) {
            ++m_delete;
            QAbstractButton *button = box->button(QMessageBox::Yes);
            if (button)
                button->click();
            else
                box->accept();
            return;
        }

        // Unknown dialog: reject so a regression cannot hang the test run.
        box->reject();
    }

    Choice m_choice;
    QTimer *m_timer = nullptr;
    int m_unsaved = 0;
    int m_delete = 0;
};

class ViewerUnsavedChangesTests : public QObject
{
    Q_OBJECT

private:
    bool prepareWindowWithEditedChinese(MainWindow &window,
                                        TranslationModel **modelOut,
                                        QComboBox **comboOut,
                                        const QString &dbPath, QString *error)
    {
        TranslationModel *model = window.findChild<TranslationModel *>();
        QComboBox *combo = window.findChild<QComboBox *>();
        if (!model || !combo) {
            if (error)
                *error = QStringLiteral("model or language combo child not found");
            return false;
        }
        if (modelOut)
            *modelOut = model;
        if (comboOut)
            *comboOut = combo;

        window.show();
        if (!model->openDatabase(dbPath, error))
            return false;

        combo->blockSignals(true);
        combo->clear();
        combo->addItem(QStringLiteral("(all languages)"), QString());
        for (const QString &lang : model->languages())
            combo->addItem(lang, lang);
        combo->setCurrentIndex(0);
        combo->blockSignals(false);
        model->setLanguageFilter(QString());

        const int row = findRow(model, QStringLiteral("zh-CN"),
                                QStringLiteral("File"));
        if (row < 0) {
            if (error)
                *error = QStringLiteral("zh-CN File row not found");
            return false;
        }
        const QModelIndex index = model->index(
            row, TranslationModel::ColMsgstr);
        if (!model->setData(index, QStringLiteral("edited-zh"),
                            Qt::EditRole)) {
            if (error)
                *error = QStringLiteral("setData failed");
            return false;
        }
        if (model->dirtyCount() != 1) {
            if (error)
                *error = QStringLiteral("expected exactly one dirty row");
            return false;
        }
        return true;
    }

    bool selectLanguage(TranslationModel *model, QComboBox *combo,
                        const QString &lang)
    {
        const int index = combo->findData(lang);
        if (index < 0)
            return false;
        combo->setCurrentIndex(index);
        return model->languageFilter() == lang;
    }

private slots:
    void deleteLanguageCancelKeepsUnsavedEdits()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dbPath = tempDir.filePath(QStringLiteral("catalog.db"));
        QString error;
        QVERIFY2(createDatabase(dbPath, &error), qPrintable(error));

        MainWindow window;
        TranslationModel *model = nullptr;
        QComboBox *combo = nullptr;
        QVERIFY2(prepareWindowWithEditedChinese(window, &model, &combo,
                                                dbPath, &error),
                 qPrintable(error));
        QVERIFY(selectLanguage(model, combo, QStringLiteral("en")));

        DialogResponder responder(DialogResponder::Cancel);
        QVERIFY(QMetaObject::invokeMethod(&window, "onDeleteLanguage",
                                         Qt::DirectConnection));

        QVERIFY2(responder.unsavedPrompts() >= 1,
                 "deleting a language did not ask about unsaved edits");
        QCOMPARE(queryValue(dbPath,
                            QStringLiteral("SELECT COUNT(*) FROM i18n_message "
                                           "WHERE lang='en'")),
                 QStringLiteral("2"));
        QCOMPARE(queryValue(dbPath,
                            QStringLiteral("SELECT msgstr FROM i18n_message "
                                           "WHERE lang='zh-CN' AND ctx='' "
                                           "AND msgid='File' AND form=0")),
                 QStringLiteral("zh-File"));

        model->setLanguageFilter(QString());
        QVERIFY(model->languages().contains(QStringLiteral("en")));
        QCOMPARE(model->dirtyCount(), 1);
        QCOMPARE(visibleMsgstr(model, QStringLiteral("zh-CN"),
                               QStringLiteral("File")),
                 QStringLiteral("edited-zh"));
    }

    void deleteLanguageDiscardDropsEditsAndDeletesLanguage()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dbPath = tempDir.filePath(QStringLiteral("catalog.db"));
        QString error;
        QVERIFY2(createDatabase(dbPath, &error), qPrintable(error));

        MainWindow window;
        TranslationModel *model = nullptr;
        QComboBox *combo = nullptr;
        QVERIFY2(prepareWindowWithEditedChinese(window, &model, &combo,
                                                dbPath, &error),
                 qPrintable(error));
        QVERIFY(selectLanguage(model, combo, QStringLiteral("en")));

        DialogResponder responder(DialogResponder::Discard);
        QVERIFY(QMetaObject::invokeMethod(&window, "onDeleteLanguage",
                                         Qt::DirectConnection));

        QVERIFY2(responder.unsavedPrompts() >= 1,
                 "deleting a language did not ask about unsaved edits");
        QCOMPARE(queryValue(dbPath,
                            QStringLiteral("SELECT COUNT(*) FROM i18n_message "
                                           "WHERE lang='en'")),
                 QStringLiteral("0"));
        QCOMPARE(queryValue(dbPath,
                            QStringLiteral("SELECT msgstr FROM i18n_message "
                                           "WHERE lang='zh-CN' AND ctx='' "
                                           "AND msgid='File' AND form=0")),
                 QStringLiteral("zh-File"));
        QVERIFY(!model->languages().contains(QStringLiteral("en")));
        QCOMPARE(model->dirtyCount(), 0);

        model->setLanguageFilter(QString());
        QCOMPARE(findRow(model, QStringLiteral("en"),
                         QStringLiteral("File")), -1);
        QCOMPARE(visibleMsgstr(model, QStringLiteral("zh-CN"),
                               QStringLiteral("File")),
                 QStringLiteral("zh-File"));
    }

    void closeEventCancelKeepsUnsavedEdits()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dbPath = tempDir.filePath(QStringLiteral("catalog.db"));
        QString error;
        QVERIFY2(createDatabase(dbPath, &error), qPrintable(error));

        MainWindow window;
        TranslationModel *model = nullptr;
        QVERIFY2(prepareWindowWithEditedChinese(window, &model, nullptr,
                                                dbPath, &error),
                 qPrintable(error));

        DialogResponder responder(DialogResponder::Cancel);
        const bool closed = window.close();

        QVERIFY2(responder.unsavedPrompts() >= 1,
                 "closing the window did not ask about unsaved edits");
        QVERIFY(!closed);
        QVERIFY(window.isVisible());
        QCOMPARE(model->dirtyCount(), 1);
        QCOMPARE(visibleMsgstr(model, QStringLiteral("zh-CN"),
                               QStringLiteral("File")),
                 QStringLiteral("edited-zh"));
        QCOMPARE(queryValue(dbPath,
                            QStringLiteral("SELECT msgstr FROM i18n_message "
                                           "WHERE lang='zh-CN' AND ctx='' "
                                           "AND msgid='File' AND form=0")),
                 QStringLiteral("zh-File"));
    }

    void closeEventDiscardClosesWithoutSaving()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dbPath = tempDir.filePath(QStringLiteral("catalog.db"));
        QString error;
        QVERIFY2(createDatabase(dbPath, &error), qPrintable(error));

        MainWindow window;
        TranslationModel *model = nullptr;
        QVERIFY2(prepareWindowWithEditedChinese(window, &model, nullptr,
                                                dbPath, &error),
                 qPrintable(error));

        DialogResponder responder(DialogResponder::Discard);
        const bool closed = window.close();

        QVERIFY2(responder.unsavedPrompts() >= 1,
                 "closing the window did not ask about unsaved edits");
        QVERIFY(closed);
        QVERIFY(!window.isVisible());
        QCOMPARE(queryValue(dbPath,
                            QStringLiteral("SELECT msgstr FROM i18n_message "
                                           "WHERE lang='zh-CN' AND ctx='' "
                                           "AND msgid='File' AND form=0")),
                 QStringLiteral("zh-File"));
    }

    void revertRestoresHiddenEditsAndReappliesFilters()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dbPath = tempDir.filePath(QStringLiteral("catalog.db"));
        QString error;
        QVERIFY2(createDatabase(dbPath, &error), qPrintable(error));

        TranslationModel model;
        QVERIFY2(model.openDatabase(dbPath, &error), qPrintable(error));
        const QString zh = QStringLiteral("zh-CN");
        const QString en = QStringLiteral("en");
        const QString file = QStringLiteral("File");
        QVERIFY(editRow(&model, en, file, QStringLiteral("")));
        QVERIFY(editRow(&model, zh, file, QStringLiteral("")));
        model.setOnlyEmpty(true);
        QCOMPARE(model.rowCount(), 2);
        model.setLanguageFilter(zh);
        model.setTextFilter(QStringLiteral("fIlE"));
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.rowAt(0)->lang, zh);
        QCOMPARE(model.dirtyCount(), 2);
        QCOMPARE(model.stats().value(en).empty, 1);
        QCOMPARE(model.stats().value(zh).total, 2);

        model.revertChanges();
        QVERIFY(!model.hasChanges());
        QCOMPARE(model.rowCount(), 0);
        QCOMPARE(model.stats().value(en).empty, 0);
        model.setOnlyEmpty(false);
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(visibleMsgstr(&model, zh, file), QStringLiteral("zh-File"));
        model.setLanguageFilter(QString());
        QCOMPARE(visibleMsgstr(&model, en, file), QStringLiteral("en-File"));
    }

    void submitHiddenPluralEditTargetsOnlyItsContextAndForm()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dbPath = tempDir.filePath(QStringLiteral("catalog.db"));
        QString error;
        QVERIFY2(createDatabase(dbPath, &error), qPrintable(error));
        // Identical original translations make a missing ctx or form in the
        // UPDATE predicate observable even with optimistic conflict checks.
        QVERIFY2(executeExternalSql(dbPath, QStringLiteral(
            "INSERT INTO i18n_message(lang,ctx,msgid,form,msgstr) VALUES "
            "('en','menu','File',0,'same'), ('en','menu','File',1,'same'), "
            "('en','toolbar','File',1,'same')"), &error), qPrintable(error));

        TranslationModel model;
        QVERIFY2(model.openDatabase(dbPath, &error), qPrintable(error));
        model.setTextFilter(QStringLiteral("MENU"));
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(model.rowAt(1)->form, 1);
        QVERIFY(model.setData(model.index(1, TranslationModel::ColMsgstr),
                              QStringLiteral("Files")));
        model.setLanguageFilter(QStringLiteral("zh-CN"));
        QCOMPARE(model.rowCount(), 0);
        QVERIFY2(model.submitChanges(&error), qPrintable(error));
        QVERIFY(!model.hasChanges());

        QVERIFY2(model.reload(&error), qPrintable(error));
        QCOMPARE(model.rowCount(), 0);
        model.setLanguageFilter(QString());
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(model.rowAt(0)->msgstr, QStringLiteral("same"));
        QCOMPARE(model.rowAt(1)->msgstr, QStringLiteral("Files"));
        model.setTextFilter(QStringLiteral("toolbar"));
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.rowAt(0)->msgstr, QStringLiteral("same"));
    }

    void deleteLanguageRollsBackMessagesWhenMetadataDeleteFails()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dbPath = tempDir.filePath(QStringLiteral("catalog.db"));
        QString error;
        QVERIFY2(createDatabase(dbPath, &error), qPrintable(error));
        QVERIFY2(executeExternalSql(dbPath, QStringLiteral(
            "CREATE TRIGGER keep_language BEFORE DELETE ON i18n_language "
            "BEGIN SELECT RAISE(ABORT, 'language in use'); END"), &error),
            qPrintable(error));

        TranslationModel model;
        QVERIFY2(model.openDatabase(dbPath, &error), qPrintable(error));
        const QString en = QStringLiteral("en");
        QVERIFY(!model.deleteLanguage(en, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(model.languages().contains(en));
        QCOMPARE(model.stats().value(en).total, 2);
        QCOMPARE(queryValue(dbPath, QStringLiteral(
            "SELECT COUNT(*) FROM i18n_message JOIN i18n_language USING(lang) "
            "WHERE lang='en'")), QStringLiteral("2"));
    }

    // ------------------------------------------------------------------
    // submitChanges must detect rows deleted or modified by another
    // connection and keep local edits dirty on conflict.
    // ------------------------------------------------------------------

    void submitChangesWritesEditedRow()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dbPath = tempDir.filePath(QStringLiteral("catalog.db"));
        QString error;
        QVERIFY2(createDatabase(dbPath, &error), qPrintable(error));

        TranslationModel model;
        QVERIFY2(model.openDatabase(dbPath, &error), qPrintable(error));
        QVERIFY(editRow(&model, QStringLiteral("zh-CN"),
                        QStringLiteral("File"), QStringLiteral("edited-zh")));
        QCOMPARE(model.dirtyCount(), 1);

        error.clear();
        QVERIFY2(model.submitChanges(&error), qPrintable(error));
        QVERIFY(error.isEmpty());
        QCOMPARE(model.dirtyCount(), 0);
        QCOMPARE(queryValue(dbPath,
                            QStringLiteral("SELECT msgstr FROM i18n_message "
                                           "WHERE lang='zh-CN' AND ctx='' "
                                           "AND msgid='File' AND form=0")),
                 QStringLiteral("edited-zh"));
    }

    void submitChangesDetectsExternallyDeletedRow()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dbPath = tempDir.filePath(QStringLiteral("catalog.db"));
        QString error;
        QVERIFY2(createDatabase(dbPath, &error), qPrintable(error));

        TranslationModel model;
        QVERIFY2(model.openDatabase(dbPath, &error), qPrintable(error));
        QVERIFY(editRow(&model, QStringLiteral("zh-CN"),
                        QStringLiteral("File"), QStringLiteral("edited-zh")));
        QCOMPARE(model.dirtyCount(), 1);

        QVERIFY2(executeExternalSql(
                     dbPath,
                     QStringLiteral("DELETE FROM i18n_message "
                                    "WHERE lang='zh-CN' AND ctx='' "
                                    "AND msgid='File' AND form=0"),
                     &error),
                 qPrintable(error));

        error.clear();
        QVERIFY2(!model.submitChanges(&error),
                 "submitChanges reported success for an externally deleted row");
        QVERIFY2(!error.isEmpty(), "conflict error message is empty");
        QCOMPARE(model.dirtyCount(), 1);
        QCOMPARE(visibleMsgstr(&model, QStringLiteral("zh-CN"),
                               QStringLiteral("File")),
                 QStringLiteral("edited-zh"));
        QCOMPARE(queryValue(dbPath,
                            QStringLiteral("SELECT COUNT(*) FROM i18n_message "
                                           "WHERE lang='zh-CN' AND ctx='' "
                                           "AND msgid='File' AND form=0")),
                 QStringLiteral("0"));
    }

    void submitChangesDetectsExternallyModifiedRow()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dbPath = tempDir.filePath(QStringLiteral("catalog.db"));
        QString error;
        QVERIFY2(createDatabase(dbPath, &error), qPrintable(error));

        TranslationModel model;
        QVERIFY2(model.openDatabase(dbPath, &error), qPrintable(error));
        QVERIFY(editRow(&model, QStringLiteral("zh-CN"),
                        QStringLiteral("File"), QStringLiteral("edited-zh")));
        QCOMPARE(model.dirtyCount(), 1);

        QVERIFY2(executeExternalSql(
                     dbPath,
                     QStringLiteral("UPDATE i18n_message SET msgstr='external-zh' "
                                    "WHERE lang='zh-CN' AND ctx='' "
                                    "AND msgid='File' AND form=0"),
                     &error),
                 qPrintable(error));

        error.clear();
        QVERIFY2(!model.submitChanges(&error),
                 "submitChanges reported success after an external modification");
        QVERIFY2(!error.isEmpty(), "conflict error message is empty");
        QCOMPARE(model.dirtyCount(), 1);
        QCOMPARE(visibleMsgstr(&model, QStringLiteral("zh-CN"),
                               QStringLiteral("File")),
                 QStringLiteral("edited-zh"));
        QCOMPARE(queryValue(dbPath,
                            QStringLiteral("SELECT msgstr FROM i18n_message "
                                           "WHERE lang='zh-CN' AND ctx='' "
                                           "AND msgid='File' AND form=0")),
                 QStringLiteral("external-zh"));
    }

    void submitChangesRollsBackAllRowsOnConflict()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dbPath = tempDir.filePath(QStringLiteral("catalog.db"));
        QString error;
        QVERIFY2(createDatabase(dbPath, &error), qPrintable(error));

        TranslationModel model;
        QVERIFY2(model.openDatabase(dbPath, &error), qPrintable(error));
        QVERIFY(editRow(&model, QStringLiteral("zh-CN"),
                        QStringLiteral("File"), QStringLiteral("edited-zh")));
        QVERIFY(editRow(&model, QStringLiteral("zh-CN"),
                        QStringLiteral("Open"), QStringLiteral("edited-zh-open")));
        QCOMPARE(model.dirtyCount(), 2);

        QVERIFY2(executeExternalSql(
                     dbPath,
                     QStringLiteral("UPDATE i18n_message SET msgstr='external-open' "
                                    "WHERE lang='zh-CN' AND ctx='' "
                                    "AND msgid='Open' AND form=0"),
                     &error),
                 qPrintable(error));

        error.clear();
        QVERIFY2(!model.submitChanges(&error),
                 "submitChanges reported success despite one conflicting row");
        QVERIFY2(!error.isEmpty(), "conflict error message is empty");
        QCOMPARE(model.dirtyCount(), 2);
        QCOMPARE(visibleMsgstr(&model, QStringLiteral("zh-CN"),
                               QStringLiteral("File")),
                 QStringLiteral("edited-zh"));
        QCOMPARE(visibleMsgstr(&model, QStringLiteral("zh-CN"),
                               QStringLiteral("Open")),
                 QStringLiteral("edited-zh-open"));
        QCOMPARE(queryValue(dbPath,
                            QStringLiteral("SELECT msgstr FROM i18n_message "
                                           "WHERE lang='zh-CN' AND ctx='' "
                                           "AND msgid='File' AND form=0")),
                 QStringLiteral("zh-File"));
        QCOMPARE(queryValue(dbPath,
                            QStringLiteral("SELECT msgstr FROM i18n_message "
                                           "WHERE lang='zh-CN' AND ctx='' "
                                           "AND msgid='Open' AND form=0")),
                 QStringLiteral("external-open"));
    }
};

QTEST_MAIN(ViewerUnsavedChangesTests)
#include "test_mainwindow.moc"

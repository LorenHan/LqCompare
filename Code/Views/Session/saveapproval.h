#ifndef LQCOMPARE_SAVEAPPROVAL_H
#define LQCOMPARE_SAVEAPPROVAL_H

#include "comparesession.h"
#include "textdocument.h"
#include <QCoreApplication>
#include <QPointer>
#include <QTabWidget>

namespace LqCompare {

// A picker can run a nested event loop. Keep the exact original page/session
// attached to its original tab container (if any); a standalone view remains
// valid without a QTabWidget. Active-tab changes alone do not replace a target.
class SaveTabApproval
{
public:
    explicit SaveTabApproval(CompareSession *session)
        : m_session(session), m_page(session ? session->widget() : nullptr)
    {
        for (QWidget *ancestor = m_page ? m_page->parentWidget() : nullptr;
             ancestor; ancestor = ancestor->parentWidget()) {
            if (auto *tabs = qobject_cast<QTabWidget *>(ancestor)) {
                if (tabs->indexOf(m_page.data()) >= 0) {
                    m_tabbed = true;
                    m_tabs = tabs;
                    break;
                }
            }
        }
    }
    QWidget *page() const { return m_page.data(); }
    bool isCurrent() const
    {
        return m_session && m_page && m_session->state() == CompareSession::State::Open
            && m_session->widget() == m_page.data()
            && (!m_tabbed || (m_tabs && m_tabs->indexOf(m_page.data()) >= 0));
    }
private:
    QPointer<CompareSession> m_session;
    QPointer<QWidget> m_page;
    QPointer<QTabWidget> m_tabs;
    bool m_tabbed = false;
};

// Capture the actual write-relevant document state, including line endings
// and the BOM/codec, not display-normalized text or a whole-session dirty
// flag. A different comparison side or a pure rule refresh can change without
// replacing the selected side's approved content. Document data shares storage.
class SaveDocumentApproval
{
public:
    explicit SaveDocumentApproval(const Text::Document &document) : m_document(document) {}
    bool matches(const Text::Document &document) const
    {
        return document.path() == m_document.path()
            && document.lines() == m_document.lines()
            && document.codecName() == m_document.codecName()
            && document.hasBom() == m_document.hasBom()
            && document.bomSavePolicy() == m_document.bomSavePolicy()
            && document.canEdit() == m_document.canEdit();
    }
private:
    Text::Document m_document;
};

inline QString saveSourceChangedMessage()
{
    return QCoreApplication::translate("SaveApproval",
        "The source or its unsaved changes changed while choosing a save file. Review the current content and save again.");
}

} // namespace LqCompare
#endif

#ifndef LQCOMPARE_MERGESAVEAPPROVAL_H
#define LQCOMPARE_MERGESAVEAPPROVAL_H

#include "saveapproval.h"
#include "textmergesession.h"

namespace LqCompare {

class MergeSaveApproval
{
public:
    explicit MergeSaveApproval(TextMergeSession *session)
        : m_session(session), m_tab(session), m_document(session->outputDocument()),
          m_base(session->basePath()), m_left(session->leftPath()), m_right(session->rightPath()),
          m_output(session->outputPath()), m_revision(session->dirtyRevision()),
          m_unresolved(session->unresolvedCount())
    {}
    bool isOriginalTarget() const { return m_tab.isCurrent(); }
    bool beforePathChange() const
    {
        return sameContent() && m_session->outputPath() == m_output
            && m_session->dirtyRevision() == m_revision;
    }
    bool afterPathChange(const Merge::OutputFile &destination) const
    {
        if (!sameContent()) return false;
        // Selecting a different output path deliberately marks the session
        // dirty once. setOutputPath also emits notifications; any additional
        // dirty revision (or actual changed content) is not the approved save.
        const bool pathChanged = m_session->outputPath() != m_output;
        return (!pathChanged || destination.matchesPath(m_session->outputPath()))
            && m_session->dirtyRevision() == m_revision + (pathChanged ? 1 : 0);
    }
private:
    bool sameContent() const
    {
        return isOriginalTarget() && m_session->basePath() == m_base
            && m_session->leftPath() == m_left && m_session->rightPath() == m_right
            && m_session->unresolvedCount() == m_unresolved
            && m_document.matches(m_session->outputDocument());
    }
    QPointer<TextMergeSession> m_session;
    SaveTabApproval m_tab;
    SaveDocumentApproval m_document;
    QString m_base, m_left, m_right, m_output;
    quint64 m_revision;
    int m_unresolved;
};

} // namespace LqCompare
#endif

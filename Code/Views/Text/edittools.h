#ifndef LQCOMPARE_EDITTOOLS_H
#define LQCOMPARE_EDITTOOLS_H

#include <QString>

class QMenu;
class QPlainTextEdit;

namespace LqCompare {
bool wholeWordAt(const QString &line, int start, int length);
void addEditorTools(QMenu *menu, QPlainTextEdit *editor);
}
#endif

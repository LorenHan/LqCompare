#ifndef LQCOMPARE_TEST_REVIEWCAPTURE_H
#define LQCOMPARE_TEST_REVIEWCAPTURE_H

#include <QApplication>
#include <QDir>
#include <QWidget>

inline bool captureReview(QWidget *widget, const QString &file)
{
    const auto folder = qEnvironmentVariable("LQCOMPARE_GALLERY");
    if (folder.isEmpty()) return true;
    QApplication::processEvents();
    return widget->grab().save(QDir(folder).filePath(file));
}

#endif

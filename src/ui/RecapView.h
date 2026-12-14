// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// "Your year, written down": the year's meetings as a few cards to flip
// through, each of which can be saved as an image.
#pragma once

#include "app/Application.h"
#include "app/Recap.h"

#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;

namespace afterline::ui {

class RecapCard;

// The serif used for the recap's big numbers (bundled DM Serif Display).
QString recapSerifFamily();

class RecapView : public QWidget {
    Q_OBJECT
public:
    explicit RecapView(AppContext ctx, QWidget *parent = nullptr);
    // The year to show by default: this year in December, last year in January.
    static int defaultYear();
    void showYear(int year);

Q_SIGNALS:
    void closeRequested();

protected:
    void keyPressEvent(QKeyEvent *e) override;

private:
    void go(int delta);
    void saveImage();
    QPixmap cardImage() const;
    void updateNav();

    AppContext m_ctx;
    Recap m_recap;
    int m_index = 0;
    QComboBox *m_year;
    RecapCard *m_card;
    QLabel *m_dots;
    QPushButton *m_prev, *m_next, *m_copy, *m_save;
};

}  // namespace afterline::ui

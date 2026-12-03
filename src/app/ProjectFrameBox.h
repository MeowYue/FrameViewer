#pragma once

#include <QSpinBox>

namespace fv {

// Store the playhead as an integer project frame in either display mode.
class ProjectFrameBox : public QSpinBox {
  public:
    static QString timeText(int frame, double fps);
    void setDisplay(bool time, double fps);
  protected:
    QString textFromValue(int frame) const override;
    int valueFromText(const QString &text) const override;
    QValidator::State validate(QString &text, int &pos) const override;
  private:
    bool m_time = false;
    double m_fps = 24.;
};

} // namespace fv

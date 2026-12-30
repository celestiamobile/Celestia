// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "qttextrequest.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QVBoxLayout>

#include <celutil/gettext.h>

namespace celestia::qt
{
namespace
{

class TextRequest final : public scripts::TextRequest
{
public:
    TextRequest(QWidget* parent, const scripts::TextRequestOptions& options, const QString& initial) :
        m_dialog(new QDialog(parent)),
        m_input(new QLineEdit(m_dialog))
    {
        m_dialog->setWindowTitle(_("Script Input"));
        auto* layout = new QVBoxLayout(m_dialog);
        for (auto text : { options.scriptPath, options.title, options.message })
        {
            if (text.empty())
                continue;
            auto* label = new QLabel(m_dialog);
            label->setTextFormat(Qt::PlainText);
            label->setWordWrap(true);
            label->setText(QString::fromUtf8(text.data(), text.size()));
            layout->addWidget(label);
        }

        m_input->setPlaceholderText(QString::fromUtf8(options.placeholder.data(), options.placeholder.size()));
        m_input->setText(initial);
        m_input->selectAll();
        layout->addWidget(m_input);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, m_dialog);
        layout->addWidget(buttons);
        QObject::connect(buttons, &QDialogButtonBox::accepted, m_dialog, &QDialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, m_dialog, &QDialog::reject);
        m_dialog->open();
    }

    ~TextRequest() override
    {
        if (m_dialog)
        {
            m_dialog->hide();
            m_dialog->deleteLater();
        }
    }

    std::optional<scripts::TextResponse> takeResponse() override
    {
        if (!m_dialog)
            return scripts::TextRequestError::Failed;
        if (m_dialog->isVisible())
            return std::nullopt;
        if (m_dialog->result() != QDialog::Accepted)
            return scripts::TextRequestError::Cancelled;
        return m_input->text().toStdString();
    }

private:
    QPointer<QDialog> m_dialog;
    QLineEdit* m_input;
};

} // namespace

std::unique_ptr<scripts::TextRequest>
showTextRequest(QWidget* parent, const scripts::TextRequestOptions& options)
{
    constexpr int MaxLineEditLength = 32767; // QLineEdit's default, in UTF-16 code units.
    const auto initial = QString::fromUtf8(options.initial.data(), options.initial.size());
    if (initial.size() > MaxLineEditLength)
        return nullptr;
    return std::make_unique<TextRequest>(parent, options, initial);
}

} // namespace celestia::qt

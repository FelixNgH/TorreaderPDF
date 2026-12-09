#pragma once
#include "EditVectorUi.h"
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QVBoxLayout>
#include <algorithm>

namespace tr::edit {
// Created on demand behind EditGate; no PDFium work is performed in a dialog.
class PageEffectDialog final : public QDialog {
public:
    QComboBox *id,*operation;
    QLineEdit* pages;
    QWidget* options;
    QFormLayout* fields;
    QLabel* error;
    QDialogButtonBox* buttons;
    PageEffectDialog(const QString& title,const QString& defaultId,const QStringList& ids,QWidget* parent)
        :QDialog(parent) {
        setObjectName("contentEditPageEffectDialog");setWindowTitle(title);setMinimumWidth(420);
        auto* layout=new QVBoxLayout(this);auto* common=new QFormLayout;
        id=new QComboBox(this);id->setObjectName("contentEditEffectId");id->setEditable(true);
        id->addItems(ids);if(ids.isEmpty())id->addItem(defaultId);
        id->setToolTip("Choose an existing tag to replace or remove it, or enter a new tag.");
        common->addRow("Tag",id);
        operation=new QComboBox(this);operation->setObjectName("contentEditEffectOperation");
        operation->addItems({"Add / replace","Remove"});common->addRow("Operation",operation);
        pages=new QLineEdit(this);pages->setObjectName("contentEditEffectPages");
        pages->setPlaceholderText("All pages, or e.g. 1,3-5");common->addRow("Pages",pages);
        layout->addLayout(common);
        options=new QWidget(this);fields=new QFormLayout(options);fields->setContentsMargins(0,0,0,0);
        layout->addWidget(options);
        error=new QLabel(this);error->setObjectName("contentEditEffectError");error->setWordWrap(true);
        layout->addWidget(error);
        buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,this);
        layout->addWidget(buttons);
        connect(buttons,&QDialogButtonBox::rejected,this,&QDialog::reject);
        connect(operation,&QComboBox::currentIndexChanged,this,[this](int value){options->setEnabled(value==0);pages->setEnabled(value==0);});
    }
    QLineEdit* line(const QString& label,const char* name,const QString& value={}) {
        auto* edit=new QLineEdit(value,options);edit->setObjectName(name);fields->addRow(label,edit);return edit;
    }
    QDoubleSpinBox* number(const QString& label,const char* name,double low,double high,double value,int decimals=2) {
        auto* spin=new QDoubleSpinBox(options);spin->setObjectName(name);spin->setRange(low,high);
        spin->setDecimals(decimals);spin->setValue(value);fields->addRow(label,spin);return spin;
    }
    bool common(QString& tag,QVector<int>& range) {
        tag=id->currentText().trimmed();
        static const QRegularExpression validTag("^[A-Za-z0-9._-]{1,100}$");
        if(!validTag.match(tag).hasMatch())return invalid("Use 1–100 letters, digits, dots, hyphens or underscores for the tag.");
        range.clear();if(operation->currentIndex()==1 || pages->text().trimmed().isEmpty())return true;
        static const QRegularExpression interval("^([0-9]+)(?:\\s*-\\s*([0-9]+))?$");
        QSet<int> selected;
        for(const auto& part:pages->text().split(',')){
            const auto match=interval.match(part.trimmed());bool ok=false;
            const auto first=match.captured(1).toInt(&ok);
            const auto last=match.captured(2).isEmpty()?first:match.captured(2).toInt();
            if(!match.hasMatch() || !ok || first<1 || last<first || last>100000)
                return invalid("Enter page numbers such as 1,3-5 (starting at 1).");
            for(int page=first;page<=last;++page)selected.insert(page-1);
        }
        range=selected.values();std::sort(range.begin(),range.end());return true;
    }
    bool invalid(const QString& message) {error->setText(message);return false;}
};

inline std::optional<VectorEditRequest> watermarkDialog(QWidget& host,const QStringList& ids) {
    PageEffectDialog dialog("Watermark","watermark",ids,&host);
    auto* kind=new QComboBox(dialog.options);kind->setObjectName("contentEditWatermarkKind");
    kind->addItems({"Text","Image"});dialog.fields->addRow("Watermark",kind);
    auto* text=dialog.line("Text","contentEditWatermarkText","DRAFT");
    auto* imageRow=new QWidget(dialog.options);auto* imageLayout=new QHBoxLayout(imageRow);imageLayout->setContentsMargins(0,0,0,0);
    auto* image=new QLineEdit(imageRow);image->setObjectName("contentEditWatermarkImage");
    auto* browse=new QPushButton("Browse…",imageRow);imageLayout->addWidget(image);imageLayout->addWidget(browse);
    dialog.fields->addRow("Image file",imageRow);
    QObject::connect(browse,&QPushButton::clicked,&dialog,[&]{
        const auto path=QFileDialog::getOpenFileName(&dialog,"Watermark image",image->text(),"Images (*.png *.jpg *.jpeg *.bmp)");
        if(!path.isEmpty())image->setText(path);
    });
    auto* size=dialog.number("Text size (pt)","contentEditWatermarkSize",1,1000,36);
    auto* color=dialog.line("Text color","contentEditWatermarkColor","#808080");
    auto* x=dialog.number("Left (pt)","contentEditWatermarkX",-100000,100000,72);
    auto* y=dialog.number("Bottom (pt)","contentEditWatermarkY",-100000,100000,72);
    auto* width=dialog.number("Image width (pt)","contentEditWatermarkWidth",.1,100000,240);
    auto* height=dialog.number("Image height (pt)","contentEditWatermarkHeight",.1,100000,120);
    auto* opacity=dialog.number("Opacity (%)","contentEditWatermarkOpacity",0,100,30);
    auto* rotation=dialog.number("Rotation (degrees)","contentEditWatermarkRotation",-360,360,-35);
    auto updateKind=[&]{const bool picture=kind->currentIndex()==1;
        imageRow->setEnabled(picture);width->setEnabled(picture);height->setEnabled(picture);
        text->setEnabled(!picture);size->setEnabled(!picture);color->setEnabled(!picture);
    };
    QObject::connect(kind,&QComboBox::currentIndexChanged,&dialog,updateKind);updateKind();
    VectorEditRequest request;
    QObject::connect(dialog.buttons,&QDialogButtonBox::accepted,&dialog,[&]{
        auto& spec=request.watermark;if(!dialog.common(spec.id,spec.pages))return;
        if(dialog.operation->currentIndex()==1){request.kind=VectorEditRequest::Kind::RemoveWatermark;dialog.accept();return;}
        spec.kind=kind->currentIndex()==1?WatermarkSpec::Kind::Image:WatermarkSpec::Kind::Text;
        const QColor parsed(color->text().trimmed());
        if(spec.kind==WatermarkSpec::Kind::Text && (text->text().trimmed().isEmpty() || !parsed.isValid())){
            dialog.invalid("Enter watermark text and a valid color.");return;
        }
        if(spec.kind==WatermarkSpec::Kind::Image && (!QFileInfo(image->text()).isFile() || !QFileInfo(image->text()).isReadable())){
            dialog.invalid("Choose a readable watermark image.");return;
        }
        request.kind=VectorEditRequest::Kind::Watermark;request.watermarkImagePath=image->text();
        spec.text=text->text();spec.textSize=float(size->value());spec.color=parsed.rgba();
        spec.position={x->value(),y->value()};spec.imageBounds={x->value(),y->value(),width->value(),height->value()};
        spec.opacity=opacity->value()/100;spec.rotationDegrees=rotation->value();dialog.accept();
    });
    if(dialog.exec()!=QDialog::Accepted)return {};
    return request;
}
} // namespace tr::edit

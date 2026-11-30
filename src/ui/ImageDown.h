#pragma once
// UX_THAT u7: thu nho anh lon (3000-4000 px) bang SmoothTransformation truc tiep ton ~50 ms/anh tren luong UI (Windows #2).
// Hai buoc: lay mau nhanh xuong ~3x dich roi lam muot => vai ms, du dep cho anh tam/thumbnail.
#include <QImage>

inline QImage downscaleToWidth(const QImage& img, int w) {
    if (img.isNull() || w >= img.width()) return img;
    if (img.width() > w * 3) return img.scaledToWidth(w * 3, Qt::FastTransformation).scaledToWidth(w, Qt::SmoothTransformation);
    return img.scaledToWidth(w, Qt::SmoothTransformation);
}
inline QImage downscaleToHeight(const QImage& img, int h) {
    if (img.isNull() || h >= img.height()) return img;
    if (img.height() > h * 3) return img.scaledToHeight(h * 3, Qt::FastTransformation).scaledToHeight(h, Qt::SmoothTransformation);
    return img.scaledToHeight(h, Qt::SmoothTransformation);
}

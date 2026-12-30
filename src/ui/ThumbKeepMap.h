// O8 (owner 14/12): chèn trang từ tệp khác vào tài liệu đang mở không được vẽ lại
// toàn bộ ảnh nhỏ sidebar. Hàm thuần này cho biết, với mỗi trang MỚI (sau khi chèn),
// trang CŨ nào còn giữ nguyên ảnh nhỏ (-1 = trang chèn vào, phải vẽ mới).
#pragma once

#include <QList>

// oldCount: số trang trước khi chèn; insertBefore: vị trí chèn (0..oldCount, kẹp vào khoảng);
// inserted: số trang đã chèn. Trang [0, insertBefore) giữ chỉ số; trang
// [insertBefore, insertBefore+inserted) là trang mới (-1); phần còn lại dời +inserted.
inline QList<int> thumbKeepMapAfterInsert(int oldCount, int insertBefore, int inserted)
{
    if (oldCount < 0) oldCount = 0;
    if (inserted < 0) inserted = 0;
    if (insertBefore < 0) insertBefore = 0;
    if (insertBefore > oldCount) insertBefore = oldCount;
    QList<int> map;
    map.reserve(oldCount + inserted);
    for (int j = 0; j < oldCount + inserted; ++j) {
        if (j < insertBefore)                    map.append(j);
        else if (j < insertBefore + inserted)    map.append(-1);
        else                                     map.append(j - inserted);
    }
    return map;
}

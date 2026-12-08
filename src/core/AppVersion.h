// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
// TR-BETA1 (18/11) — chuỗi phiên bản HIỂN THỊ của app.
//  • Bản thường: TR_DISPLAY_VERSION == FELIXPDF_VERSION ("2.5.0") — không đổi gì.
//  • Bản beta (-DTR_BETA_NO_AI=ON): "2.5.0" " beta1" ghép literal = "2.5.0 beta1".
// Chỉ dùng cho tiêu đề cửa sổ + About + ui-dump. Log nội bộ và UpdateChecker
// vẫn so trên FELIXPDF_VERSION thuần ("2.5.0") — không dính hậu tố beta.
#pragma once

#ifndef TR_DISPLAY_VERSION
#  if defined(TR_EDIT_BETA) && TR_EDIT_BETA
#    define TR_DISPLAY_VERSION FELIXPDF_VERSION "-edit-beta"
#  elif defined(TR_BETA_NO_AI)
#    ifndef TR_BETA_LABEL
#      define TR_BETA_LABEL " beta1"
#    endif
#    define TR_DISPLAY_VERSION FELIXPDF_VERSION TR_BETA_LABEL
#  else
#    define TR_DISPLAY_VERSION FELIXPDF_VERSION
#  endif
#endif

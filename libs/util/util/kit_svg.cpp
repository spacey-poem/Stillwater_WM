// The kit's own pictures, built in so they need no files at run time: the folder every folder
// icon is drawn on, and the trash by how full it is. The folder-open animation
// (libs/ui/ui/kit/lottie_glyphs.cpp, kFolderOpenJson) starts from the same folder: change both.
#include "util/icon_theme_spec.hpp"

namespace stillwater::icons {

namespace {
constexpr const char kFolder[] = R"svg(<svg viewBox="0 0 64 64" xmlns="http://www.w3.org/2000/svg">
 <defs>
  <linearGradient id="front" x1="0" y1="53" x2="0" y2="19" gradientUnits="userSpaceOnUse">
   <stop offset="0" stop-color="rgb(94,120,126)"/>
   <stop offset="1" stop-color="rgb(160,174,177)"/>
  </linearGradient>
 </defs>
 <path d="M8 11L21 11C24.5 11 24.5 16 28 16L56 16C58.761 16 61 18.239 61 21L61 48.125C61 50.886 58.761 53.125 56 53.125L8 53.125C5.239 53.125 3 50.886 3 48.125L3 16C3 13.239 5.239 11 8 11Z" fill="rgb(88,105,115)"/>
 <rect x="3" y="19" width="58" height="34.125" rx="5" fill="url(#front)"/>
)svg";
constexpr const char kTrashEmpty[] = R"svg(<svg style="clip-rule:evenodd;fill-rule:evenodd;stroke-linejoin:round;stroke-miterlimit:2" viewBox="0 0 48 48" xmlns="http://www.w3.org/2000/svg">
 <defs>
  <linearGradient id="body" x1="0" y1="59" x2="0" y2="23" gradientUnits="userSpaceOnUse">
   <stop style="stop-color:rgb(94,120,126)" offset="0"/>
   <stop style="stop-color:rgb(160,174,177)" offset="1"/>
  </linearGradient>
 </defs>
 <g transform="scale(.75)">
  <rect x="26.5" y="11.5" width="11" height="7" rx="2.5" style="fill:none;stroke:rgb(88,105,115);stroke-width:3"/>
  <path d="m13 23h38l-2.4 32c-.15 2.2-2 4-4.3 4h-24.6c-2.3 0-4.15-1.8-4.3-4z" style="fill:url(#body)"/>
  <path d="m24 29 .7 24m7.3-24v24m8-24-.7 24" style="fill:none;stroke:rgb(88,105,115);stroke-opacity:.35;stroke-width:2.2;stroke-linecap:round"/>
  <rect x="9" y="17" width="46" height="7" rx="3" style="fill:rgb(88,105,115)"/>
 </g>
</svg>
)svg";
constexpr const char kTrashTwo[] = R"svg(<svg style="clip-rule:evenodd;fill-rule:evenodd;stroke-linejoin:round;stroke-miterlimit:2" viewBox="0 0 48 48" xmlns="http://www.w3.org/2000/svg">
 <defs>
  <linearGradient id="body" x1="0" y1="59" x2="0" y2="23" gradientUnits="userSpaceOnUse">
   <stop style="stop-color:rgb(94,120,126)" offset="0"/>
   <stop style="stop-color:rgb(160,174,177)" offset="1"/>
  </linearGradient>
 </defs>
 <g transform="scale(.75)">
  <g transform="rotate(-14 24.5 15.0)">
   <rect x="17" y="5" width="15" height="20" rx="1.6" style="fill:rgb(255,255,255);stroke:rgb(213,220,224);stroke-width:.8"/>
   <path d="M20.0 9.0h9.0M20.0 12.2h9.0M20.0 15.4h9.0M20.0 18.6h5.4" style="fill:none;stroke:rgb(176,190,197);stroke-width:1.2;stroke-linecap:round"/>
  </g>
  <g transform="rotate(10 38.5 13.0)">
   <rect x="31" y="3" width="15" height="20" rx="1.6" style="fill:rgb(255,255,255);stroke:rgb(213,220,224);stroke-width:.8"/>
   <path d="M34.0 7.0h9.0M34.0 10.2h9.0M34.0 13.4h9.0M34.0 16.6h5.4" style="fill:none;stroke:rgb(176,190,197);stroke-width:1.2;stroke-linecap:round"/>
  </g>
  <path d="m13 23h38l-2.4 32c-.15 2.2-2 4-4.3 4h-24.6c-2.3 0-4.15-1.8-4.3-4z" style="fill:url(#body)"/>
  <path d="m24 29 .7 24m7.3-24v24m8-24-.7 24" style="fill:none;stroke:rgb(88,105,115);stroke-opacity:.35;stroke-width:2.2;stroke-linecap:round"/>
  <rect x="9" y="17" width="46" height="7" rx="3" style="fill:rgb(88,105,115)"/>
 </g>
</svg>
)svg";
constexpr const char kTrashSome[] = R"svg(<svg style="clip-rule:evenodd;fill-rule:evenodd;stroke-linejoin:round;stroke-miterlimit:2" viewBox="0 0 48 48" xmlns="http://www.w3.org/2000/svg">
 <defs>
  <linearGradient id="body" x1="0" y1="59" x2="0" y2="23" gradientUnits="userSpaceOnUse">
   <stop style="stop-color:rgb(94,120,126)" offset="0"/>
   <stop style="stop-color:rgb(160,174,177)" offset="1"/>
  </linearGradient>
 </defs>
 <g transform="scale(.75)">
  <g transform="rotate(-26 19.0 17.0)">
   <rect x="12" y="8" width="14" height="18" rx="1.6" style="fill:rgb(255,255,255);stroke:rgb(213,220,224);stroke-width:.8"/>
   <path d="M15.0 12.0h8.0M15.0 15.2h8.0M15.0 18.4h8.0M15.0 21.6h4.8" style="fill:none;stroke:rgb(176,190,197);stroke-width:1.2;stroke-linecap:round"/>
  </g>
  <g transform="rotate(-8 28.5 13.0)">
   <rect x="21" y="3" width="15" height="20" rx="1.6" style="fill:rgb(255,255,255);stroke:rgb(213,220,224);stroke-width:.8"/>
   <path d="M24.0 7.0h9.0M24.0 10.2h9.0M24.0 13.4h9.0M24.0 16.6h5.4" style="fill:none;stroke:rgb(176,190,197);stroke-width:1.2;stroke-linecap:round"/>
  </g>
  <g transform="rotate(8 39.5 12.0)">
   <rect x="32" y="2" width="15" height="20" rx="1.6" style="fill:rgb(255,255,255);stroke:rgb(213,220,224);stroke-width:.8"/>
   <path d="M35.0 6.0h9.0M35.0 9.2h9.0M35.0 12.4h9.0M35.0 15.6h5.4" style="fill:none;stroke:rgb(176,190,197);stroke-width:1.2;stroke-linecap:round"/>
  </g>
  <g transform="rotate(24 47.0 16.0)">
   <rect x="40" y="7" width="14" height="18" rx="1.6" style="fill:rgb(255,255,255);stroke:rgb(213,220,224);stroke-width:.8"/>
   <path d="M43.0 11.0h8.0M43.0 14.2h8.0M43.0 17.4h8.0M43.0 20.6h4.8" style="fill:none;stroke:rgb(176,190,197);stroke-width:1.2;stroke-linecap:round"/>
  </g>
  <circle cx="27" cy="15" r="5" style="fill:rgb(236,239,241);stroke:rgb(190,200,205);stroke-width:.8"/>
  <path d="M24.2 14.2l1.8 1.5 1.5 -2.2 2.0 1.8M26.0 17.2l1.5 -1.0 1.5 0.8" style="fill:none;stroke:rgb(176,190,197);stroke-width:.9;stroke-linecap:round"/>
  <circle cx="43" cy="16" r="4" style="fill:rgb(236,239,241);stroke:rgb(190,200,205);stroke-width:.8"/>
  <path d="M40.8 15.4l1.4 1.2 1.2 -1.8 1.6 1.4M42.2 17.8l1.2 -0.8 1.2 0.6" style="fill:none;stroke:rgb(176,190,197);stroke-width:.9;stroke-linecap:round"/>
  <path d="m13 23h38l-2.4 32c-.15 2.2-2 4-4.3 4h-24.6c-2.3 0-4.15-1.8-4.3-4z" style="fill:url(#body)"/>
  <path d="m24 29 .7 24m7.3-24v24m8-24-.7 24" style="fill:none;stroke:rgb(88,105,115);stroke-opacity:.35;stroke-width:2.2;stroke-linecap:round"/>
  <rect x="9" y="17" width="46" height="7" rx="3" style="fill:rgb(88,105,115)"/>
 </g>
</svg>
)svg";
constexpr const char kTrashFull[] = R"svg(<svg style="clip-rule:evenodd;fill-rule:evenodd;stroke-linejoin:round;stroke-miterlimit:2" viewBox="0 0 48 48" xmlns="http://www.w3.org/2000/svg">
 <defs>
  <linearGradient id="body" x1="0" y1="59" x2="0" y2="23" gradientUnits="userSpaceOnUse">
   <stop style="stop-color:rgb(94,120,126)" offset="0"/>
   <stop style="stop-color:rgb(160,174,177)" offset="1"/>
  </linearGradient>
 </defs>
 <g transform="scale(.75)">
  <g transform="rotate(-18 22.5 10.5)">
   <rect x="15" y="1" width="15" height="19" rx="1.6" style="fill:rgb(255,255,255);stroke:rgb(213,220,224);stroke-width:.8"/>
   <path d="M18.0 5.0h9.0M18.0 8.2h9.0M18.0 11.4h9.0M18.0 14.6h5.4" style="fill:none;stroke:rgb(176,190,197);stroke-width:1.2;stroke-linecap:round"/>
  </g>
  <g transform="rotate(14 41.5 9.5)">
   <rect x="34" y="0" width="15" height="19" rx="1.6" style="fill:rgb(255,255,255);stroke:rgb(213,220,224);stroke-width:.8"/>
   <path d="M37.0 4.0h9.0M37.0 7.2h9.0M37.0 10.4h9.0M37.0 13.6h5.4" style="fill:none;stroke:rgb(176,190,197);stroke-width:1.2;stroke-linecap:round"/>
  </g>
  <circle cx="14" cy="15" r="5" style="fill:rgb(236,239,241);stroke:rgb(190,200,205);stroke-width:.8"/>
  <path d="M11.2 14.2l1.8 1.5 1.5 -2.2 2.0 1.8M13.0 17.2l1.5 -1.0 1.5 0.8" style="fill:none;stroke:rgb(176,190,197);stroke-width:.9;stroke-linecap:round"/>
  <circle cx="24" cy="10" r="5.5" style="fill:rgb(236,239,241);stroke:rgb(190,200,205);stroke-width:.8"/>
  <path d="M21.0 9.2l1.9 1.6 1.6 -2.5 2.2 1.9M22.9 12.5l1.6 -1.1 1.6 0.8" style="fill:none;stroke:rgb(176,190,197);stroke-width:.9;stroke-linecap:round"/>
  <circle cx="35" cy="8" r="5" style="fill:rgb(236,239,241);stroke:rgb(190,200,205);stroke-width:.8"/>
  <path d="M32.2 7.2l1.8 1.5 1.5 -2.2 2.0 1.8M34.0 10.2l1.5 -1.0 1.5 0.8" style="fill:none;stroke:rgb(176,190,197);stroke-width:.9;stroke-linecap:round"/>
  <circle cx="46" cy="13" r="5" style="fill:rgb(236,239,241);stroke:rgb(190,200,205);stroke-width:.8"/>
  <path d="M43.2 12.2l1.8 1.5 1.5 -2.2 2.0 1.8M45.0 15.2l1.5 -1.0 1.5 0.8" style="fill:none;stroke:rgb(176,190,197);stroke-width:.9;stroke-linecap:round"/>
  <circle cx="29" cy="16" r="4.5" style="fill:rgb(236,239,241);stroke:rgb(190,200,205);stroke-width:.8"/>
  <path d="M26.5 15.3l1.6 1.3 1.3 -2.0 1.8 1.6M28.1 18.0l1.3 -0.9 1.3 0.7" style="fill:none;stroke:rgb(176,190,197);stroke-width:.9;stroke-linecap:round"/>
  <g transform="rotate(-38 12.5 17.0)">
   <rect x="6" y="9" width="13" height="16" rx="1.6" style="fill:rgb(255,255,255);stroke:rgb(213,220,224);stroke-width:.8"/>
   <path d="M9.0 13.0h7.0M9.0 16.2h7.0M9.0 19.4h7.0M9.0 22.6h4.2" style="fill:none;stroke:rgb(176,190,197);stroke-width:1.2;stroke-linecap:round"/>
  </g>
  <circle cx="41" cy="17" r="3.5" style="fill:rgb(236,239,241);stroke:rgb(190,200,205);stroke-width:.8"/>
  <path d="M39.1 16.5l1.2 1.1 1.1 -1.6 1.4 1.2M40.3 18.6l1.1 -0.7 1.1 0.5" style="fill:none;stroke:rgb(176,190,197);stroke-width:.9;stroke-linecap:round"/>
  <path d="m13 23h38l-2.4 32c-.15 2.2-2 4-4.3 4h-24.6c-2.3 0-4.15-1.8-4.3-4z" style="fill:url(#body)"/>
  <path d="m24 29 .7 24m7.3-24v24m8-24-.7 24" style="fill:none;stroke:rgb(88,105,115);stroke-opacity:.35;stroke-width:2.2;stroke-linecap:round"/>
  <rect x="9" y="17" width="46" height="7" rx="3" style="fill:rgb(88,105,115)"/>
  <g transform="rotate(30 50.5 23.0)">
   <rect x="45" y="16" width="11" height="14" rx="1.6" style="fill:rgb(255,255,255);stroke:rgb(213,220,224);stroke-width:.8"/>
   <path d="M48.0 20.0h5.0M48.0 23.2h5.0M48.0 26.4h5.0M48.0 29.6h3.0" style="fill:none;stroke:rgb(176,190,197);stroke-width:1.2;stroke-linecap:round"/>
  </g>
 </g>
</svg>
)svg";
}  // namespace

std::string folderSvg(const std::string &over) { return kFolder + over + "</svg>\n"; }

std::string bundledSvg(const std::string &name) {
    if (name == "folder" || name == "inode-directory" || name.rfind("folder-", 0) == 0) return folderSvg();
    if (name == "stillwater-trash-empty") return kTrashEmpty;
    if (name == "stillwater-trash-two") return kTrashTwo;
    if (name == "stillwater-trash-some") return kTrashSome;
    if (name == "stillwater-trash-full") return kTrashFull;
    return {};
}

}  // namespace stillwater::icons

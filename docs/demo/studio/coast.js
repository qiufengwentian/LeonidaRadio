(() => {
  const coast = document.getElementById('coast');
  if (!coast) return;
  const buildings = [
    [0,304,58,158],[48,333,40,129],[80,274,44,188],[116,311,68,151],
    [174,350,36,112],[205,288,62,174],[260,322,47,140],[298,252,36,210],
    [325,283,63,179],[380,334,72,128],[443,301,47,161],[483,352,66,110],
    [544,321,42,141],[579,285,45,177],[617,344,64,118],[674,309,49,153],
    [716,349,53,113],[763,325,40,137],[796,360,65,102],
  ];
  let city = '';
  for (const [x,y,w,h] of buildings) {
    city += `<path d="M${x} 465V${y}h${w}v${h}Z" fill="#151c35"/><path d="M${x+3} ${y}h${w-6}" stroke="#b7798855"/>`;
    for (let row = y+12; row < 454; row += 14) {
      for (let col = x+7; col < x+w-5; col += 11) {
        const n = ((col*13 + row*7) % 23);
        if (n > 9) city += `<rect x="${col}" y="${row}" width="3" height="5" fill="${n>17?'#ffc39c':'#91b0b8'}" opacity="${n>17?'.65':'.24'}"/>`;
      }
    }
  }
  let shimmer = '';
  for (let i=0; i<30; i++) {
    const y=463+i*4.1, spread=16+i*2.15;
    const x=287-spread+Math.sin(i*2.8)*13;
    shimmer += `<path d="M${x} ${y}h${spread*1.8}" stroke="${i%3?'#f1a08b':'#ffcfaa'}" stroke-width="${i%4===0?2.2:1}" opacity="${.32-i*.007}"/>`;
  }
  const palm = (x,y,s,lean=1) => `<g transform="translate(${x} ${y}) scale(${s*lean} ${s})">
    <path d="M-12 0Q8-108 2-205Q-2-265-12-307L-2-310Q25-233 22-154Q22-67 7 0Z" fill="#091525"/>
    <g fill="#0a1728">
      <path d="M-6-308Q-100-363-157-307Q-94-333-17-299Q-96-320-144-271Q-70-294-4-298Z"/>
      <path d="M-7-309Q-66-393-119-366Q-66-358-15-301Q-73-346-119-321Q-59-321-5-299Z"/>
      <path d="M-5-310Q4-401 61-413Q24-375 2-305Q42-371 99-365Q49-341 2-298Z"/>
      <path d="M0-306Q90-360 151-315Q89-332 8-299Q106-321 161-266Q94-291 3-293Z"/>
      <path d="M1-303Q77-292 102-223Q53-271-2-292Q-12-255-39-222Q-28-270-10-308Z"/>
    </g>
    <g fill="none" stroke="#46616b" stroke-opacity=".21" stroke-width="1.1">
      <path d="M-3-308Q-87-343-143-307M-3-308Q71-341 143-314M-4-307Q11-371 54-405"/>
      <path d="M12-27l-17-4M15-49l-17-4M17-72L0-77M19-97l-17-5M19-124l-16-5M17-152l-14-5M14-181l-13-5M10-210l-12-4"/>
    </g>
  </g>`;
  coast.innerHTML = `<defs>
    <linearGradient id="cs-sky" x2="0" y2="1"><stop stop-color="#172842"/><stop offset=".38" stop-color="#65506a"/><stop offset=".68" stop-color="#c27b88"/><stop offset="1" stop-color="#efb194"/></linearGradient>
    <radialGradient id="cs-afterglow" cx=".2" cy=".52" r=".56"><stop stop-color="#f8bf9c" stop-opacity=".55"/><stop offset=".48" stop-color="#e99b8e" stop-opacity=".12"/><stop offset="1" stop-color="#d7788e" stop-opacity="0"/></radialGradient>
    <linearGradient id="cs-sea" x2="0" y2="1"><stop stop-color="#746478"/><stop offset=".36" stop-color="#354557"/><stop offset="1" stop-color="#172e40"/></linearGradient>
    <linearGradient id="cs-road" x1="0" y1="0" x2=".6" y2="1"><stop stop-color="#293344"/><stop offset="1" stop-color="#101d2c"/></linearGradient>
    <linearGradient id="cs-roadlight" x1="0" x2="1"><stop stop-color="#e6a9a0" stop-opacity=".01"/><stop offset=".45" stop-color="#e3a79b" stop-opacity=".15"/><stop offset="1" stop-color="#697c92" stop-opacity=".01"/></linearGradient>
    <linearGradient id="cs-shadow" x1="0" x2="1"><stop stop-color="#081224" stop-opacity="0"/><stop offset=".48" stop-color="#081224" stop-opacity=".15"/><stop offset=".72" stop-color="#081224" stop-opacity=".65"/><stop offset="1" stop-color="#081224" stop-opacity=".9"/></linearGradient>
    <linearGradient id="cs-bottom" x2="0" y2="1"><stop offset=".3" stop-color="#071221" stop-opacity="0"/><stop offset="1" stop-color="#071221" stop-opacity=".58"/></linearGradient>
    <filter id="cs-glow"><feGaussianBlur stdDeviation="5"/></filter>
    <clipPath id="cs-sunclip"><circle cx="286" cy="326" r="73"/></clipPath>
    <pattern id="cs-grain" width="6" height="6" patternUnits="userSpaceOnUse"><path d="M0 0h1v1H0zM3 4h1v1H3z" fill="#fff" opacity=".027"/></pattern>
  </defs>
  <rect width="1440" height="810" fill="url(#cs-sky)"/>
  <rect width="1440" height="600" fill="url(#cs-afterglow)"/>
  <g fill="none" stroke-linecap="round">
    <path d="M-30 178Q172 151 362 180T729 163M57 209Q216 193 392 213M384 137Q552 120 698 144M-20 267Q116 248 207 263" stroke="#f1b8b0" stroke-opacity=".11" stroke-width="13"/>
    <path d="M-30 184Q164 157 359 186T730 169M383 145Q544 131 695 150" stroke="#53617c" stroke-opacity=".28" stroke-width="4"/>
  </g>
  <circle cx="286" cy="326" r="83" fill="#ffd6ab" opacity=".13" filter="url(#cs-glow)"/>
  <circle cx="286" cy="326" r="73" fill="#ffd0a4"/>
  <g clip-path="url(#cs-sunclip)" fill="#c27e86"><path d="M209 349h154v3H209zM207 361h158v5H207zM211 375h151v7H211zM212 390h150v9H212z"/></g>
  <path d="M0 408Q89 389 145 408T283 406T434 417T618 410T816 416L1440 407V476H0Z" fill="#705f7a" opacity=".55"/>
  <g opacity=".48" fill="#424360"><path d="M41 450V375h22v-20h7v20h31v75M157 450V369h54v81M283 450V347h40v103M347 450V387h76v63M492 450V370h38v80M599 450V382h61v68M742 450V356h34v94"/></g>
  ${city}
  <path d="M0 460H1440V810H0Z" fill="url(#cs-sea)"/>
  <path d="M0 462H1060" stroke="#edac9c" stroke-opacity=".45"/>
  ${shimmer}
  <g stroke="#b7a0a7" stroke-opacity=".12" fill="none"><path d="M0 480h142m253 1h124m91 11h151M13 512h176m212-6h110m82 21h165M0 547h112m115 8h134m76-15h164M48 580h182m286 7h198M825 491h128m-173 68h188"/></g>
  <g fill="#f8bb98" opacity=".34"><rect x="337" y="468" width="2" height="31"/><rect x="454" y="467" width="2" height="18"/><rect x="607" y="467" width="2" height="35"/><rect x="716" y="467" width="2" height="19"/></g>
  <path d="M1440 503C1110 507 902 519 738 545C542 576 382 635 238 810H1440Z" fill="#152536"/>
  <path d="M1440 532C1148 523 933 543 767 574C557 614 421 687 334 810H1440Z" fill="url(#cs-road)"/>
  <path d="M1440 537C1140 531 933 551 772 581C565 621 436 692 352 810" fill="none" stroke="#e3b6a8" stroke-opacity=".42" stroke-width="3"/>
  <path d="M1440 563C1160 549 960 567 802 601C651 634 558 683 493 747" fill="none" stroke="#f3c7a7" stroke-opacity=".55" stroke-width="3" stroke-dasharray="45 29"/>
  <path d="M1440 586C1186 570 1016 590 858 620C717 646 618 706 553 810H1096C1082 706 1178 636 1440 646Z" fill="url(#cs-roadlight)"/>
  <path d="M1440 511C1115 512 903 527 735 554C520 588 365 652 227 810" fill="none" stroke="#80949d" stroke-width="2" opacity=".55"/>
  <path d="M1440 520C1115 521 905 536 738 563C526 598 370 663 238 810" fill="none" stroke="#101c2b" stroke-width="5"/>
  <g stroke="#1c2b3a" stroke-width="4"><path d="M1313 514v22M1173 517v23M1048 522v24M939 531v24M841 543v27M750 558v29M661 579v32M571 606v35M475 644v41M375 697v46M279 766v44"/></g>
  <g stroke="#152333" fill="none"><path d="M665 589V436q0-13 13-13h28" stroke-width="4"/><path d="M946 538V440q0-10 10-10h20" stroke-width="3"/><path d="M1164 523V452q0-8 8-8h13" stroke-width="2"/></g>
  <g fill="#ffd4ab"><ellipse cx="705" cy="424" rx="9" ry="2"/><ellipse cx="976" cy="431" rx="6" ry="1.5"/><ellipse cx="1185" cy="445" rx="4" ry="1"/></g>
  <g fill="#ffc79b" opacity=".25" filter="url(#cs-glow)"><ellipse cx="705" cy="426" rx="15" ry="6"/><ellipse cx="976" cy="432" rx="10" ry="4"/></g>
  ${palm(83,663,1.52,.95)}${palm(481,589,.76,1)}${palm(563,572,.53,-1)}${palm(960,525,.56,-1)}
  <path d="M0 625Q129 612 230 661L343 810H0Z" fill="#0a1929"/>
  <g fill="#0b1a2a"><path d="M0 703q31-46 62-16q-7-53 33-54q30 10 28 43q48-31 73 9q41-6 66 44L316 810H0Z"/><path d="M0 810V751l59-38-25 49 67-22-40 39 93-20-57 40 99-7-41 18Z"/></g>
  <g transform="translate(858 607)"><ellipse cx="0" cy="17" rx="48" ry="10" fill="#050e1b" opacity=".65"/><path d="M-41 9l7-18 22-11h31l19 15 8 17-2 10h-84Z" fill="#162839"/><path d="M-20-7l12-10h24l12 11Z" fill="#51627a"/><path d="M-38 7h76l-2 12h-70Z" fill="#111f2d"/><path d="M-36 10h18m35 0h18" stroke="#ff727f" stroke-width="3"/><path d="M-34 10h14m-2 0h2m18 0h14" stroke="#ff727f" stroke-width="6" opacity=".28" filter="url(#cs-glow)"/><path d="M-25 23l-5 36m55-36 8 36" stroke="#df6981" stroke-width="6" opacity=".06"/></g>
  <rect width="1440" height="810" fill="url(#cs-bottom)"/>
  <rect width="1440" height="810" fill="url(#cs-shadow)"/>
  <rect width="1440" height="810" fill="url(#cs-grain)"/>
  `;
})();

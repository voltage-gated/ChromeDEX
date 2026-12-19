# ChatGPT Tool Folder

ChatGPT에서 MCP 앱/도구(DevSpace 등)를 쓸 때 매 호출마다 쌓이는 알림 행과 위젯 박스를 답변(턴)마다 `🔧 도구 호출 N회` 한 줄로 접는 Chrome 확장(Manifest V3)입니다. 외부 라이브러리나 빌드 없이 동작합니다.

## 설치 / 업데이트

1. `chrome://extensions` → 오른쪽 위 **개발자 모드** 켜기
2. **압축해제된 확장 프로그램 로드** → 이 폴더(`manifest.json`이 있는 곳) 선택
3. 업데이트할 때는 확장 카드의 **새로고침(↻)**을 누른 뒤 ChatGPT 탭도 새로고침

Chrome 111 이상이 필요합니다(`:has()` 선택자와 `world: MAIN` 콘텐츠 스크립트).

## 동작 방식 (v0.5.0)

- `content.js`가 답변(턴)마다 도구 항목을 찾아 `data-tfc-tool="<종류>"` 속성을 붙이고, `content.css`는 이 속성만 숨깁니다. CSS `:has()`는 쓰지 않습니다(v0.4.3에서 넓은 `:has()` 규칙을 쓸 때 실제 페이지에서 수십 초짜리 멈춤이 함께 관찰됨).
  - `block`: MCP 앱(`[data-mcp-app-portal-target]`)이나 CSP 배지가 든 `[data-chatgpt-search-message-ids]`의 부모 항목. 메인 목록의 `block-…` 칸과 펼쳐진 활동 패널의 클래스 없는 칸 모두 해당
  - `row`: `text-size-chat > div > activity-header` 모양의 단계 요약 행. 같은 모양이지만 `flex-1` 바로 아래에 있는 "N 동안 처리함"·"생각 중" 헤더는 제외
  - `step`: 활동 패널(`gap-4`) 안에서 해설(MarkdownRoot)이 없는 행
  - `waiting`: "Waiting for a tool result."만 담긴 칸
- DOM에 노드가 추가되면 최대 0.8초에 한 번, 바뀐 답변과 진행 중인 답변만 다시 표시하고 요약 바(`🔧 도구 호출 N회`)를 첫 항목 앞에 둡니다. 바를 누르면 그 답변의 항목이 모두 펼쳐집니다.
- **완료된 답변의 위젯 로드 보류** (`inject-main.js`): 앱 위젯 iframe(`*.oaiusercontent.com`)의 주소를 한 틱 붙잡았다가, **완료된 답변**(`data-talvt-turn-state="complete"`) 안에 있으면 아예 불러오지 않고(src 없음, 탐색도 없음), **진행 중인 답변**의 위젯은 정상적으로 불러옵니다. 진행 중인 답변의 위젯까지 막으면 ChatGPT가 위젯 응답을 기다리느라 정지 버튼·로딩 상태가 오래 이어지고 결국 "메시지 전송 시간이 초과되었습니다" 상태가 되는 것으로 보였습니다(v0.3.x 사용 중 관찰, 확장을 끄면 바로 정상). 도구 실행 요청 자체는 건드리지 않습니다.

## 팝업 설정

- 도구 알림 접기
- 완료된 답변의 위젯 로드 보류 (RAM 절약)
- 완료된 턴 애니메이션 정지
- 화면 밖 턴 렌더 생략 (`content-visibility`)
- 추가 위젯 호스트 패턴
- **진단 정보 복사**: 클릭할 때만 아래 진단을 JSON으로 수집합니다. 복사 성공 시 UTF-8 기준 크기(KB)와 힌트 개수, 첫 3개 힌트를 팝업에 표시합니다.

### 진단 정보 (v0.4.1)

- `summary`: 버전, ISO 수집 시각, Chrome 메이저 버전, ID를 마스킹한 경로, 한국어 자동 판정 `hints`. 접히지 않은 흔적, 긴 해설을 포함한 숨김 대상, 완료/진행 중 위젯, 정지 버튼, 오류 문구, long task, MAIN 설정 미수신을 한눈에 확인합니다.
- `settings`, `main`: 적용 설정과 MAIN world의 동기 상태 응답(`tfc:status-request` → JSON 문자열 `tfc:status`). `main`은 설정 수신 여부, 보류 설정, 현재 held 수, 누적 released 수, held의 연결/분리 수, 호스트별 수를 담으며 응답이 없으면 `null`입니다. 설정 없이 3초 뒤 fail-open해도 `settingsKnown`은 `false`로 남습니다.
- `turns`: state, 최상위 숨김 대상 수와 종류별 `folded`(block/step/row/waiting, 중복 없이 waiting 우선), 요약 바·첫 항목 앞 위치·펼침 상태, 위젯(total/held/loaded), CSP·활동 헤더·Markdown 수, 본문 자체를 기록하지 않는 숫자 형태의 텍스트 길이. `tools`/`folded`는 펼침 상태에서도 숨김 **대상**을 셉니다. `loaded`는 위젯 src가 할당되었다는 뜻이며 교차 출처 로드 완료까지 확인하지 않습니다.
- `page`: DOM 요소 수, iframe 수·호스트별 집계(`*.web-sandbox.oaiusercontent.com`으로 통합; held 주소도 반영), 정지 버튼 존재와 일치 선택자, 고정 오류/연결 문구의 `{phrase, count}`, JS heap MB(지원 시), 애니메이션·cadencedShimmer 수. 배너 검사는 main의 텍스트 노드 최대 30,000개이며 문구를 포함한 일반 답변도 감지될 수 있습니다. `scanLimitReached`로 검사 한도를 확인합니다.
- `perf`: refresh 횟수·마지막/평균/최대 ms·마지막 시각·처리 턴 수 합, MutationObserver 콜백 수, 50ms 이상 long task 횟수·최장·최근 5개 시각/길이(미지원 시 `null`). 상시 계측은 카운터와 시간 측정만 수행하며 DOM 진단은 실행하지 않습니다.
- `missed`(최대 10개): 숨김 대상 밖 CSP/MCP portal·frame/활동 헤더 흔적(생각 헤더 제외), 짧은 도구 라벨, 턴 state, 최대 10단계 조상 체인과 깊이 3 구조. `missedCount`는 제한 전 총수입니다.
- `overHidden`(최대 5개): 숨김 대상 중 Markdown을 포함하거나 텍스트가 300자를 넘는 항목의 사유·숫자 길이·턴 state·깊이 2 구조. `overHiddenCount`는 제한 전 총수입니다. 정상적인 긴 도구 요약도 잡힐 수 있으므로 오탐 **후보**입니다.
- `thoughtHeaders`: 생각 헤더 총수와 최대 5개의 표시 여부(`checkVisibility` 미지원 시 `null`). `recentErrors`는 최근 확장 오류 5개의 시각·안전한 오류 유형만 보존합니다.
- 대화 본문·사용자 메시지·모델 답변은 넣지 않습니다. 구조에는 태그, class 앞 70자, data-* **키**, 자식 수만 담고 속성 값·URL·aria 내용은 제외합니다. 허용된 텍스트는 60자 이하 도구 라벨, 고정 오류 문구, 호스트 이름뿐입니다. JSON이 60KB를 넘으면 큰 배열/호스트 집계부터 줄이고 `truncated`에 필드와 제거 수를 남깁니다.

## ChatGPT UI가 바뀌어 접히지 않을 때

진단 결과의 `missed` 항목을 보고 `content.css`의 선택자와 `content.js`의 `TOOL_BLOCK` / `TOOL_STEP`을 **함께** 수정합니다.

## 테스트

- `node test/patterns.test.js`: 문구·호스트 판별 함수 테스트
- `test/mock.html`: 실제 구조를 재현한 페이지입니다. Chrome에서 열면 약 3초 뒤 `<body data-result>`에 결과(요약 바, 보이는 도구/CSP 수, 생각 헤더·답변·해설 표시 여부)가 기록됩니다. 실행 예:
  `chrome --headless=new --allow-file-access-from-files --virtual-time-budget=6000 --dump-dom file:///.../test/mock.html`

# ChromeDEX / WEB CODER

Chrome에서 웹 ChatGPT를 쓸 때도 Codex처럼 프로젝트 단위로 작업하고 싶어 만든 개인용 프로그램입니다. ChromeDEX라는 이름은 Chrome과 Codex에서 따왔습니다.

## 개발 배경

웹 ChatGPT로 소프트웨어 한글화와 코딩 작업을 하면서 로컬 PC의 파일을 직접 수정하고 프로그램을 실행할 수 있도록 MCP 환경을 구성했습니다. 작업 규모가 커지자 새 대화를 시작할 때마다 어디까지 진행했는지 정리하고 작업 폴더와 파일을 다시 설명하는 일이 잦아졌습니다.

이 과정을 줄이려고 처음에는 Python과 JavaScript로 ChromeDEX라는 웹 대시보드를 만들었습니다. 이후 자주 쓰는 기능을 중심으로 C++과 WebView2를 이용해 Windows용 WEB CODER를 새로 만들었고, 개발 후반에는 주로 이 프로그램을 사용했습니다.

## WEB CODER

큰 프로젝트를 여러 대화 세션에 걸쳐 이어가는 데 가장 신경을 썼습니다. 프로젝트마다 작업 폴더와 진행 상황을 저장하고, 대화가 길어지거나 한도에 도달하면 새 대화로 인계할 수 있게 했습니다. 인계 메시지가 전달되고 새 대화의 주소가 확인된 뒤에만 해당 프로젝트에 연결된 대화를 바꿉니다.

두 프로젝트를 한 화면에서 관리할 수 있고, 응답이 멈추거나 도구 연결에 문제가 생기면 상태를 확인하고 복구할 수 있습니다. 웹 화면이 멈춰도 PC에서는 작업이 계속될 수 있어 기존 명령을 자동으로 다시 보내지 않도록 했습니다.

로컬 PC 연결과 작업 관리에는 AgentDock, DevSpace, Desktop Commander, Tailscale을 사용했습니다.

![두 프로젝트를 나란히 연 WEB CODER 작업 탭](docs/images/webcoder-work.png)

*WEB CODER v0.8.40에서 예시 프로젝트 두 개를 연 작업 탭입니다.*

### ChatGPT Tool Folder

도구를 호출할 때마다 비슷한 알림과 위젯이 화면을 차지해 답변을 읽으려면 한참씩 스크롤해야 했습니다. 그래서 Claude로 Chrome 확장 프로그램을 따로 만들어, 답변마다 반복되는 도구 호출 내역을 `🔧 도구 호출 N회` 한 줄로 접고 필요할 때 펼쳐 볼 수 있게 했습니다.

이후 [ChatGPT Tool Folder v0.5.0](<WEB CODER/extensions/chatgpt-tool-folder-v0.5.0/>)을 WEB CODER에 이식했습니다.

![도구 호출 8회를 한 줄로 접은 화면](docs/images/tool-folder.png)

*확장 프로그램의 테스트 페이지에서 예시 도구 호출 8개를 한 줄로 접은 모습입니다.*

## WEB CODER 빌드

Windows x64에서 Visual Studio Build Tools(C++ 데스크톱 개발, Windows SDK)와 WebView2 Runtime을 사용합니다.

1. [Microsoft.Web.WebView2 1.0.4191.47](https://www.nuget.org/packages/Microsoft.Web.WebView2/1.0.4191.47) 패키지(.nupkg)를 ZIP으로 열어 `WEB CODER/vendor/Microsoft.Web.WebView2.1.0.4191.47/`에 압축을 풉니다. 이 폴더 바로 아래에 `build/native/include/WebView2.h`가 있어야 합니다.
2. `WEB CODER/build.cmd`의 `VCVARS`가 설치된 `vcvars64.bat`를 가리키는지 확인합니다. 기본 경로는 `C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat`입니다.
3. `WEB CODER` 폴더에서 `build.cmd`를 실행한 뒤 `Run-WebCoder.cmd`로 시작합니다.

로컬 파일 작업에 사용하는 외부 도구는 별도로 연결해야 합니다.

## 개발 종료

2026년 12월, ChatGPT와 Codex의 사용 환경이 통합되면서 별도 프로그램을 유지할 필요가 줄어 개발을 종료했습니다. 당시 사용한 소스 코드와 개발 자료를 개인 기록으로 남겨둡니다.

| 폴더 | 내용 |
|---|---|
| [WEB CODER](<WEB CODER/>) | 마지막으로 사용한 Windows 프로그램(v0.8.40) |
| [WebChat-Control](WebChat-Control/) | 초기 ChromeDEX의 상태 관리·복구 코드와 테스트 발췌 |

개발 전반에 AI 코딩 도구를 활용했습니다.

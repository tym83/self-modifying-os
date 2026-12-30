# Установка ОС, которая изменяет саму себя

[English version](INSTALL.md)

Это исследовательская операционная система, в которой несколько ядер работают на одной машине и по очереди пересобирают друг друга. На этой странице описано, как установить её в виде приложения: в поде работает целая машина, а на странице в браузере видны консоли ядер и каждый раунд пересборки в тот момент, когда он идёт. Описанная версия — исследовательская сборка вех 0–1B из [дизайн-документа](docs/design.ru.md). Устанавливать её на отдельный компьютер рано, и образа диска в каталоге нет.

## Что вы получите

| Приложение | Что оно делает | Cozystack | Любой Kubernetes | Свой компьютер |
| --- | --- | --- | --- | --- |
| Self-modifying OS | Запускает машину в эмуляторе и показывает ядра за работой | да | да, с Helm | да, в kind |
| Self-modifying OS Handbook | Документация в виде сайта, на английском языке | да | да, с Helm | да, в kind |
| Self-modifying OS Lab | Пять упражнений в браузере, в которых выполняется протокол ядер; на английском языке | да | да, с Helm | да, в kind |
| Self-modifying OS Workbench | Все три приложения одним заказом | да | нет, ему нужны Flux и каталог Cozystack; установите чарты | нет |

Машине нужна нода с процессором amd64, потому что ядра она собирает компилятором для этого процессора. Аппаратная виртуализация, привилегии и том ей не нужны: процессоры эмулирует QEMU, и под соответствует уровню `restricted` из [Pod Security Standards](https://kubernetes.io/docs/concepts/security/pod-security-standards/). Образ со справочником и упражнениями собран и для arm64.

## В Cozystack

[Cozystack](https://cozystack.io) — платформа для построения облаков. Администратор подключает к ней каталоги приложений, а тенанты заказывают приложения оттуда.

### Что понадобится

- Cozystack 1.7.1 или новее: более ранние версии не умеют подключать каталог таким способом.
- Чтобы подключить каталог, нужен kubeconfig администратора платформы. Чтобы заказывать из него, нужен kubeconfig тенанта или роль `super-admin` в нём. Роли `admin` доступны только приложения из состава Cozystack.
- Для машины в квоте тенанта должно быть 1 CPU и 384 МиБ памяти в запросах и 3 CPU и 384 МиБ в пределах. Справочник и упражнения запрашивают по 10m CPU и 16 МиБ.

### Где взять cozypkg и flux

Нужны `cozypkg`, программа для работы с пакетами Cozystack, и `flux`, с помощью которой `cozypkg` скачивает каталог. Возьмите `cozypkg` из последнего релиза Cozystack, даже если ваша платформа старее. Эти команды устанавливают обе программы в `~/.local/bin` в Linux. Для компьютера с процессором ARM укажите `ARCH=arm64`:

```bash
ARCH=amd64
mkdir -p ~/.local/bin && cd "$(mktemp -d)"
curl -fsSLO https://github.com/cozystack/cozystack/releases/download/v1.8.1/cozypkg-linux-$ARCH.tar.gz
curl -fsSLO https://github.com/cozystack/cozystack/releases/download/v1.8.1/cozypkg-checksums.txt
sha256sum --check --ignore-missing cozypkg-checksums.txt
tar -xzf cozypkg-linux-$ARCH.tar.gz -C ~/.local/bin cozypkg
curl -fsSLO https://github.com/fluxcd/flux2/releases/download/v2.10.2/flux_2.10.2_linux_$ARCH.tar.gz
curl -fsSLO https://github.com/fluxcd/flux2/releases/download/v2.10.2/flux_2.10.2_checksums.txt
sha256sum --check --ignore-missing flux_2.10.2_checksums.txt
tar -xzf flux_2.10.2_linux_$ARCH.tar.gz -C ~/.local/bin flux
cd - && export PATH="$HOME/.local/bin:$PATH"
```

Каждая проверка должна напечатать `OK`. После этого `cozypkg --version` выводит `cozypkg version v1.8.1`, а `flux --version` — `flux version 2.10.2`. В тех же релизах есть архивы для macOS: в их именах вместо `linux` стоит `darwin`, а вместо `sha256sum` там нужна команда `shasum -a 256`.

### Подключить каталог (администратору)

Это делается один раз для всей платформы, с kubeconfig её администратора:

```bash
cozypkg tap oci://ghcr.io/tym83/self-modifying-os/catalog:v0.1.0
```

Теперь платформа знает о каталоге, но тенанты его ещё не видят. Приложения становятся им доступны, когда создан `Package`:

```bash
kubectl apply -f - <<EOF
apiVersion: cozystack.io/v1alpha1
kind: Package
metadata:
  name: selfos.apps
spec:
  variant: default
EOF
kubectl wait package/selfos.apps --for=condition=Ready --timeout=5m
```

После этого API-сервер Cozystack перезапускается, чтобы узнать о новых видах объектов. Это занимает до трёх минут. Дождитесь, пока новые виды появятся в списке и перезапуск закончится:

```bash
until kubectl api-resources --api-group=apps.cozystack.io 2>/dev/null | grep -i selfos; do sleep 5; done
kubectl -n cozy-system rollout status deployment/cozystack-api
```

**Не отвечайте на вопросы `cozypkg add` нажатием Enter.** Команда `tap` в конце предлагает выполнить `cozypkg add selfos.apps`, которая создаёт такой же `Package`. В версии 1.8.1 она может сначала спросить о варианте пакетов платформы, которые каталогу не нужны, например `cozystack.keycloak`, и по нажатию Enter установит их. Если вы увидели такой вопрос, нажмите Ctrl-C: пока вы не ответили на последний, ничего не создаётся. Затем воспользуйтесь манифестом.

Каталог подписывает workflow, который его собрал. До подключения подпись можно проверить программой [cosign](https://docs.sigstore.dev/cosign/system_config/installation/):

```bash
cosign verify ghcr.io/tym83/self-modifying-os/catalog:v0.1.0 \
  --certificate-identity https://github.com/tym83/self-modifying-os/.github/workflows/publish.yml@refs/heads/master \
  --certificate-oidc-issuer https://token.actions.githubusercontent.com
```

### Заказать приложения (тенанту)

Откройте в панели каталог своего тенанта: приложения находятся в разделе Operating Systems. То же самое манифестами, для тенанта с именем `example`:

```bash
kubectl apply -f - <<EOF
apiVersion: apps.cozystack.io/v1alpha1
kind: Selfos
metadata:
  name: demo
  namespace: tenant-example
spec:
  host: selfos.example.org
---
apiVersion: apps.cozystack.io/v1alpha1
kind: SelfosHandbook
metadata:
  name: demo
  namespace: tenant-example
spec:
  host: selfos-handbook.example.org
---
apiVersion: apps.cozystack.io/v1alpha1
kind: SelfosLab
metadata:
  name: demo
  namespace: tenant-example
spec:
  host: selfos-lab.example.org
EOF
kubectl -n tenant-example get selfoses,selfoshandbooks,selfoslabs
```

Имена должны указывать на ingress вашего тенанта. Какие имена на него указывают, знает администратор. После этого страницы открываются по адресу `https://` с этим именем. Машина спрашивает пользователя, это `visitor`, и пароль:

```bash
kubectl -n tenant-example get tenantsecret selfos-demo-credentials \
  -o go-template='{{.data.password | base64decode}}{{"\n"}}'
```

Без `host` посмотреть страницу может только администратор платформы, потому что ролям тенанта перенаправлять порты не разрешено:

```bash
kubectl -n tenant-example port-forward service/selfos-demo 8080:80
```

Service двух других приложений называются `selfos-handbook-demo` и `selfos-lab-demo`.

### Удалить

Сначала тенанты удаляют свои заказы:

```bash
kubectl -n tenant-example delete selfoses,selfoshandbooks,selfoslabs demo
```

Затем администратор удаляет пакет и отключает каталог. Команда `cozypkg del` попросит подтверждения:

```bash
cozypkg del selfos.apps
cozypkg untap selfos.apps
```

Если удалить пакет, пока заказы существуют, они продолжат работать, но увидеть или удалить их через `apps.cozystack.io` будет уже нельзя.

## В любом Kubernetes

Понадобятся `kubectl`, [Helm](https://helm.sh/docs/intro/install/) 3.8 или новее и кластер с нодой amd64, у которой не меньше трёх процессоров. Cozystack и Flux не нужны.

### Запустить машину

```bash
helm install demo oci://ghcr.io/tym83/self-modifying-os/charts/selfos --version 0.1.0 \
  --namespace selfos --create-namespace --wait
kubectl -n selfos get secret demo-credentials -o go-template='{{.data.password | base64decode}}{{"\n"}}'
kubectl -n selfos port-forward service/demo 8080:80
```

Вторая команда печатает пароль. Последнюю не останавливайте, откройте <http://localhost:8080/> и войдите как `visitor`. Что видно на странице и сколько длятся раунды, рассказывает [Наблюдение за машиной](marketplace/repos/selfos/packages/apps/selfos/README.ru.md).

С параметрами `--set host=selfos.example.org,ingressClassName=nginx` чарт создаёт Ingress. Он работает по HTTPS, если в `tlsSecret` указан секрет с сертификатом. Пароль передаётся с каждым запросом, поэтому без сертификата используйте Ingress только в сети, которой доверяете.

### Установить справочник и упражнения

```bash
helm install handbook oci://ghcr.io/tym83/self-modifying-os/charts/selfos-handbook --version 0.1.0 \
  --namespace selfos --create-namespace --wait
helm install lab oci://ghcr.io/tym83/self-modifying-os/charts/selfos-lab --version 0.1.0 \
  --namespace selfos --create-namespace --wait
kubectl -n selfos port-forward service/lab 8081:80
```

Откройте <http://localhost:8081/>. Справочник доступен через `service/handbook`.

### Удалить приложения

```bash
helm uninstall demo handbook lab --namespace selfos
kubectl delete namespace selfos
```

## На своём компьютере

[kind](https://kind.sigs.k8s.io/) запускает кластер в Docker. Для всех трёх приложений достаточно компьютера amd64 с четырьмя процессорами:

```bash
kind create cluster --name selfos
```

Дальше выполните разделы [Запустить машину](#запустить-машину) и [Установить справочник и упражнения](#установить-справочник-и-упражнения). На компьютере с процессором ARM, например на Mac с чипом M, под машины останется в состоянии `Pending`. Команда `kind delete cluster --name selfos` удаляет всё.

## Если что-то не работает

| Что вы видите | Что делать |
| --- | --- |
| Под машины остаётся в состоянии `Pending` | Причину называет `kubectl describe pod`. Поду нужны нода amd64 и 1 CPU; в тенанте проверьте ещё и квоту |
| В родословной есть запись `probation failed: silent`, хотя ошибок в этот прогон не закладывали, или ядро признано замолчавшим | Ядрам не хватило процессорного времени, и они не уложились в срок. Увеличьте `resources.cpu` или перенесите под на менее загруженную ноду |
| Страница сообщает, что машина выключена | Она выключается через 30 минут после последнего раунда. Начните прогон на странице или укажите `idleMinutes` равным `0` |
| На странице идёт новый прогон, которого вы не запускали | Под был создан заново. Прогон при этом начинается сначала, потому что диски машины существуют, только пока существует под |
| Браузер не принимает пароль | После удаления и новой установки пароль другой. Прочитайте секрет ещё раз |
| `secrets is forbidden` в тенанте | Читайте `tenantsecret`, а не `secret` |

Вопросы и сообщения об ошибках: <https://github.com/tym83/self-modifying-os/issues>.

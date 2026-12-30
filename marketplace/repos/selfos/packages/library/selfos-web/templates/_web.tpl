{{- define "selfos-web.selector" -}}
app.kubernetes.io/name: {{ .Chart.Name }}
app.kubernetes.io/instance: {{ .Release.Name }}
{{- end }}

{{- define "selfos-web.labels" -}}
{{ include "selfos-web.selector" . }}
app.kubernetes.io/version: {{ .Chart.Version | replace "+" "_" | quote }}
app.kubernetes.io/part-of: self-modifying-os
app.kubernetes.io/managed-by: {{ .Release.Service }}
{{- end }}

{{- define "selfos-web.service" -}}
apiVersion: v1
kind: Service
metadata:
  name: {{ .Release.Name }}
  labels: {{- include "selfos-web.labels" . | nindent 4 }}
spec:
  selector: {{- include "selfos-web.selector" . | nindent 4 }}
  ports:
    - {name: http, port: 80, targetPort: http}
{{- end }}

{{- /*
The Ingress of an application, only when a host is given. In Cozystack the
class, the issuer and the wildcard certificate are the platform's: it puts them
into _namespace and _cluster. Elsewhere the class and the Secret with the
certificate come from the values.
*/}}
{{- define "selfos-web.ingress" -}}
{{- if .Values.host }}
{{- $ns := .Values._namespace | default dict }}
{{- $cluster := .Values._cluster | default dict }}
{{- $class := .Values.ingressClassName | default $ns.ingress | default "" }}
{{- $wildcard := index $cluster "wildcard-secret-name" | default "" }}
{{- $issued := and $cluster (not $wildcard) (not .Values.tlsSecret) }}
{{- $tls := or $cluster .Values.tlsSecret }}
apiVersion: networking.k8s.io/v1
kind: Ingress
metadata:
  name: {{ .Release.Name }}
  labels: {{- include "selfos-web.labels" . | nindent 4 }}
  annotations:
    nginx.ingress.kubernetes.io/ssl-redirect: {{ ternary "true" "false" (not (empty $tls)) | quote }}
    {{- if $issued }}
    {{- if eq (index $cluster "solver" | default "http01") "http01" }}
    acme.cert-manager.io/http01-ingress-ingressclassname: {{ $class | quote }}
    {{- end }}
    cert-manager.io/cluster-issuer: {{ index $cluster "issuer-name" | default "letsencrypt-prod" }}
    {{- end }}
spec:
  {{- with $class }}
  ingressClassName: {{ . | quote }}
  {{- end }}
  {{- if $tls }}
  tls:
    - hosts: [{{ .Values.host | quote }}]
      {{- if .Values.tlsSecret }}
      secretName: {{ .Values.tlsSecret | quote }}
      {{- else if $issued }}
      secretName: {{ .Release.Name }}-tls
      {{- end }}
  {{- end }}
  rules:
    - host: {{ .Values.host | quote }}
      http:
        paths:
          - path: /
            pathType: Prefix
            backend:
              service:
                name: {{ .Release.Name }}
                port: {name: http}
{{- end }}
{{- end }}

{{- /*
The site with the handbook and the lab: one image, two applications that open
it on different pages. Takes a dict: root, the context of the chart, and start,
the path that / leads to. nginx is configured in the image.
*/}}
{{- define "selfos-web.site" -}}
{{- $root := .root }}
apiVersion: v1
kind: ConfigMap
metadata:
  name: {{ $root.Release.Name }}-start
  labels: {{- include "selfos-web.labels" $root | nindent 4 }}
data:
  start.conf: |
    location = / { return 302 {{ .start }}; }
---
apiVersion: apps/v1
kind: Deployment
metadata:
  name: {{ $root.Release.Name }}
  labels: {{- include "selfos-web.labels" $root | nindent 4 }}
spec:
  replicas: {{ $root.Values.replicas }}
  selector:
    matchLabels: {{- include "selfos-web.selector" $root | nindent 6 }}
  template:
    metadata:
      labels: {{- include "selfos-web.selector" $root | nindent 8 }}
    spec:
      automountServiceAccountToken: false
      securityContext:
        runAsNonRoot: true
        runAsUser: 101
        runAsGroup: 101
        seccompProfile: {type: RuntimeDefault}
      containers:
        - name: site
          image: {{ $root.Files.Get "images/site.tag" | trim | quote }}
          ports:
            - {name: http, containerPort: 8080}
          readinessProbe:
            httpGet: {path: {{ .start }}, port: http}
          livenessProbe:
            httpGet: {path: {{ .start }}, port: http}
            initialDelaySeconds: 10
          resources:
            requests: {cpu: 10m, memory: 16Mi}
            limits: {cpu: 200m, memory: 64Mi}
          securityContext:
            allowPrivilegeEscalation: false
            readOnlyRootFilesystem: true
            capabilities: {drop: [ALL]}
          volumeMounts:
            - {name: tmp, mountPath: /tmp}
            - {name: start, mountPath: /etc/nginx/start, readOnly: true}
      volumes:
        - {name: tmp, emptyDir: {sizeLimit: 32Mi}}
        - {name: start, configMap: {name: {{ $root.Release.Name }}-start}}
{{- end }}

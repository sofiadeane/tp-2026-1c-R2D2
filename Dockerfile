# Entorno para compilar y probar el TP (los modulos solo compilan en Linux).
FROM ubuntu:24.04
RUN apt-get update -qq && apt-get install -y -qq build-essential ca-certificates git libreadline-dev python3
# Version fija de las commons: un cambio de la biblioteca no puede romper las pruebas solo
RUN git clone -q https://github.com/sisoputnfrba/so-commons-library /opt/commons \
 && git -C /opt/commons checkout -q d254756a38d97b96716e88d336589f67b3ee6cbd \
 && make -C /opt/commons/src debug install \
 && ldconfig
WORKDIR /tp

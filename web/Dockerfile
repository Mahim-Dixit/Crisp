FROM node:22-alpine AS build
WORKDIR /app
COPY web/package*.json ./
RUN npm install --no-audit --no-fund
COPY web/ ./
ARG VITE_CRISP_API_URL=/
ARG VITE_CRISP_API_TOKEN=
ENV VITE_CRISP_API_URL=${VITE_CRISP_API_URL}
ENV VITE_CRISP_API_TOKEN=${VITE_CRISP_API_TOKEN}
RUN npm run build

FROM nginx:stable-alpine
COPY --from=build /app/dist /usr/share/nginx/html
COPY docker/nginx.conf /etc/nginx/conf.d/default.conf
EXPOSE 80

---
title: "{{ replace (replaceRE `^[0-9]{4}-[0-9]{2}-[0-9]{2}-` "" .File.ContentBaseName) "-" " " | title }}"
date: {{ now.Format "2006-01-02" }}
summary: ""
draft: false
---

Write your news entry here.

<!-- Optional: wrap human-authored prose with > [!HUMAN] or HUMAN:START / HUMAN:END -->
